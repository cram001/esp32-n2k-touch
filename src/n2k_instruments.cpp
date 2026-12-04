#include "n2k_instruments.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include "N2kMessages.h"
#include "n2k_sources.hpp"
#include "n2k_waypoints.hpp"
#include "esp_timer.h"
#include "psram_object.hpp"
#ifdef ESP_PLATFORM
#include "esp_log.h"
#endif

namespace {
struct Waypoint { bool used=false;uint8_t source=255;N2kWaypoint item; };
// Read/reset exclusively by the N2K task. ISR/driver buffers and shared source
// records remain in internal RAM. Capacities and wire/settings formats are fixed.
struct NavigationTables {
    std::array<Waypoint,32> waypoints{};
    std::array<uint64_t,254> names{};
    std::array<int64_t,254> navigation_updated{};
    std::array<uint32_t,254> targets{};
    NavigationTables(){targets.fill(UINT32_MAX);}
    void reset(){
        waypoints.fill(Waypoint{});names.fill(0);navigation_updated.fill(0);
        targets.fill(UINT32_MAX);
    }
};
PsramObject<NavigationTables> navigation;
void publish(const tN2kMsg &msg,DataMetric metric,double value,uint8_t instance=255,uint8_t kind=255,HeadingReference reference=HeadingReference::Unknown) {
    if(value!=N2kDoubleNA && std::isfinite(value))n2k_sources_publish(metric,msg.Source,instance,kind,value,reference);
}
HeadingReference reference(tN2kHeadingReference ref) {
    return ref==N2khr_true?HeadingReference::True:ref==N2khr_magnetic?HeadingReference::Magnetic:HeadingReference::Unknown;
}
void temperature(const tN2kMsg &msg,tN2kTempSource source,uint8_t instance,double value) {
    DataMetric metric=DataMetric::EnvironmentalTemperature;
    switch(source){
    case N2kts_SeaTemperature:metric=DataMetric::WaterTemperature;break;
    case N2kts_OutsideTemperature:metric=DataMetric::AirTemperature;break;
    case N2kts_InsideTemperature:case N2kts_MainCabinTemperature:metric=DataMetric::CabinTemperature;break;
    case N2kts_EngineRoomTemperature:metric=DataMetric::EngineRoomTemperature;break;
    case N2kts_ExhaustGasTemperature:metric=DataMetric::EngineExhaustTemperature;break;
    default:break;
    }
    publish(msg,metric,value,instance,static_cast<uint8_t>(source));
}
void waypoint_name(const tN2kMsg &msg) {
    const auto &tables=*navigation.get();
    // Route lists can continue after navigation stops. They must not keep an
    // obsolete active target alive beyond the display's 30-second deadline.
    if(!tables.navigation_updated[msg.Source] || esp_timer_get_time()-tables.navigation_updated[msg.Source]>=30000000)return;
    for(const auto &w:tables.waypoints)if(w.used && w.source==msg.Source && w.item.id==tables.targets[msg.Source] && w.item.name[0]){
        n2k_sources_publish(DataMetric::WaypointName,msg.Source,255,255,0,HeadingReference::Unknown,false,0,w.item.name.data());return;
    }
    // A changed target without a matching name must not retain the old name.
    n2k_sources_publish(DataMetric::WaypointName,msg.Source,255,255,0,HeadingReference::Unknown,false,0,"");
}
}
bool n2k_instruments_init(){
    if(navigation.get())return true;
    const bool ready=navigation.initialize();
#ifdef ESP_PLATFORM
    if(ready)ESP_LOGI("n2k_instruments","Navigation tables: %u bytes at %p (PSRAM)",unsigned(sizeof(NavigationTables)),static_cast<void *>(navigation.get()));
    else ESP_LOGE("n2k_instruments","Navigation PSRAM allocation failed");
#endif
    return ready;
}
void n2k_instruments_reset(){if(navigation.get())navigation.get()->reset();}
void n2k_instruments_receive(const tN2kMsg &msg) {
    if(msg.Source>=254)return;
    if(!navigation.get() && !n2k_instruments_init())return;
    auto &waypoints=navigation.get()->waypoints;
    auto &names=navigation.get()->names;
    auto &navigation_updated=navigation.get()->navigation_updated;
    auto &targets=navigation.get()->targets;
    if(msg.PGN==60928 && msg.DataLen==8){
        uint64_t name=0;for(unsigned i=0;i<8;++i)name|=static_cast<uint64_t>(msg.Data[i])<<(8*i);
        if(!name || name==UINT64_MAX)return;
        if(names[msg.Source]!=name){
            for(auto &w:waypoints)if(w.used && w.source==msg.Source)w={};
            targets[msg.Source]=UINT32_MAX;
            navigation_updated[msg.Source]=0;
            names[msg.Source]=name;
        }
        n2k_sources_name(msg.Source,name);return;
    }
    if(msg.PGN==126996 && msg.DataLen>=134){
        char model[33]{};for(unsigned i=0;i<32 && msg.Data[4+i] && msg.Data[4+i]!=255;++i)model[i]=msg.Data[4+i]>=32&&msg.Data[4+i]<127?msg.Data[4+i]:'?';
        n2k_sources_model(msg.Source,model);return;
    }
    if(msg.PGN==129285 || msg.PGN==130074){
        std::array<N2kWaypoint,16> decoded{};size_t count=0;
        if(!n2k_decode_waypoints(msg.PGN,msg.Data,msg.DataLen,decoded.data(),decoded.size(),count))return;
        for(size_t i=0;i<count;++i){
            auto found=std::find_if(waypoints.begin(),waypoints.end(),[&](const Waypoint &w){return w.used&&w.source==msg.Source&&w.item.id==decoded[i].id;});
            if(found==waypoints.end())found=std::find_if(waypoints.begin(),waypoints.end(),[](const Waypoint&w){return !w.used;});
            if(found!=waypoints.end()){found->used=true;found->source=msg.Source;found->item=decoded[i];}
        }
        waypoint_name(msg);return;
    }
    const int minimum=msg.PGN==127489?26:msg.PGN==127497?9:msg.PGN==127506?11:msg.PGN==129029?43:msg.PGN==129284?34:msg.PGN==128275?14:8;
    if(msg.DataLen<minimum)return;
    switch(msg.PGN){
    case 126992:{unsigned char sid;uint16_t days;double seconds;tN2kTimeSource source;
        if(ParseN2kPGN126992(msg,sid,days,seconds,source) && days!=UINT16_MAX && seconds!=N2kDoubleNA && seconds>=0 && seconds<86400)
            publish(msg,DataMetric::UtcTime,days*86400.0+seconds,255,source);
        break;}
    case 127245:{double rudder,order;unsigned char instance;tN2kRudderDirectionOrder direction;
        if(ParseN2kPGN127245(msg,rudder,instance,direction,order))publish(msg,DataMetric::RudderAngle,rudder,instance);
        break;}
    case 127251:{unsigned char sid;double rate;
        if(ParseN2kPGN127251(msg,sid,rate))publish(msg,DataMetric::RateOfTurn,rate);
        break;}
    case 127257:{unsigned char sid;double yaw,pitch,roll;
        if(ParseN2kPGN127257(msg,sid,yaw,pitch,roll)){publish(msg,DataMetric::Yaw,yaw);publish(msg,DataMetric::Pitch,pitch);publish(msg,DataMetric::Roll,roll);}break;}
    case 128000:{unsigned char sid;double leeway;
        if(ParseN2kPGN128000(msg,sid,leeway))publish(msg,DataMetric::Leeway,leeway);
        break;}
    case 130576:{int8_t port,starboard;
        if(ParseN2kPGN130576(msg,port,starboard)){
            if(port>=0&&port<=100)publish(msg,DataMetric::PortTrimTab,port);
            if(starboard>=0&&starboard<=100)publish(msg,DataMetric::StarboardTrimTab,starboard);
        }break;}
    case 127493:{unsigned char instance,status;tN2kTransmissionGear gear;double pressure,temp;
        if(ParseN2kPGN127493(msg,instance,gear,pressure,temp,status)){
            if(static_cast<unsigned>(gear)<=2)publish(msg,DataMetric::TransmissionGear,static_cast<unsigned>(gear),instance);
            else n2k_sources_invalidate(DataMetric::TransmissionGear,msg.Source,instance);
            publish(msg,DataMetric::TransmissionOilPressure,pressure,instance);publish(msg,DataMetric::TransmissionOilTemperature,temp,instance);
        }break;}
    case 127497:{unsigned char instance;double used,average,economy,instant;
        if(ParseN2kPGN127497(msg,instance,used,average,economy,instant)){
            publish(msg,DataMetric::EngineTripFuelUsed,used,instance);publish(msg,DataMetric::EngineAverageFuelRate,average,instance);
            publish(msg,DataMetric::EngineEconomyFuelRate,economy,instance);publish(msg,DataMetric::EngineInstantFuelRate,instant,instance);
        }break;}
    case 127508:{unsigned char instance,sid;double volts,amps,temp;
        if(ParseN2kPGN127508(msg,instance,volts,amps,temp,sid)){
            publish(msg,DataMetric::BatteryVoltage,volts,instance);publish(msg,DataMetric::BatteryCurrent,amps,instance);publish(msg,DataMetric::BatteryTemperature,temp,instance);
        }break;}
    case 127506:{unsigned char sid,instance,soc,health;tN2kDCType type;double remaining,ripple,capacity;
        if(ParseN2kPGN127506(msg,sid,instance,type,soc,health,remaining,ripple,capacity)){
            if(soc<=100)publish(msg,DataMetric::BatterySoc,soc,instance,type);
            if(health<=100)publish(msg,DataMetric::DcStateOfHealth,health,instance,type);
            if(remaining!=N2kDoubleNA)publish(msg,DataMetric::BatteryTimeToGo,remaining/60.0,instance,type);
            publish(msg,DataMetric::DcRippleVoltage,ripple,instance,type);publish(msg,DataMetric::DcCapacity,capacity,instance,type);
        }break;}
    case 127751:{
        // Pinned NMEA2000 Get3ByteDouble does not sign-extend negative current.
        // Decode the single-frame wire layout directly (CANboat PGN 127751).
        const uint8_t instance=msg.Data[1];
        const uint16_t volts=uint16_t(msg.Data[2]) | uint16_t(msg.Data[3])<<8;
        const uint32_t raw=uint32_t(msg.Data[4]) | uint32_t(msg.Data[5])<<8 | uint32_t(msg.Data[6])<<16;
        const int32_t amps=(raw&0x800000)?int32_t(raw)-0x1000000:int32_t(raw);
        if(volts<0xfffd)publish(msg,DataMetric::DcVoltage,volts*0.1,instance);
        else n2k_sources_invalidate(DataMetric::DcVoltage,msg.Source,instance);
        if(raw<0x7ffffd || raw>0x7fffff)publish(msg,DataMetric::DcCurrent,amps*0.01,instance);
        else n2k_sources_invalidate(DataMetric::DcCurrent,msg.Source,instance);
        break;}
    case 127250:{
        unsigned char sid;double h,d,v;tN2kHeadingReference ref;
        if(ParseN2kPGN127250(msg,sid,h,d,v,ref)){
            if(v!=N2kDoubleNA && std::abs(v)<=3.141592653589793)publish(msg,DataMetric::MagneticVariation,v);
            if(reference(ref)!=HeadingReference::Unknown)publish(msg,DataMetric::Heading,h,255,255,reference(ref));
        }break;
    }
    case 127258:{unsigned char sid;tN2kMagneticVariation source;uint16_t days;double v;
        if(ParseN2kPGN127258(msg,sid,source,days,v) && v!=N2kDoubleNA && std::abs(v)<=3.141592653589793)publish(msg,DataMetric::MagneticVariation,v);
        break;}
    case 127488:{unsigned char instance;double rpm,boost;int8_t trim;
        if(ParseN2kPGN127488(msg,instance,rpm,boost,trim)&&instance<2){publish(msg,DataMetric::EngineRpm,rpm,instance);publish(msg,DataMetric::EngineBoostPressure,boost,instance);if(trim>=-100&&trim<=100)publish(msg,DataMetric::EngineTrim,trim,instance);}break;}
    case 127489:{unsigned char instance;double oilp,oilt,coolt,voltage,rate,hours,coolp,fuelp;int8_t load,torque;
        if(ParseN2kPGN127489(msg,instance,oilp,oilt,coolt,voltage,rate,hours,coolp,fuelp,load,torque)&&instance<2){
            publish(msg,DataMetric::EngineOilPressure,oilp,instance);publish(msg,DataMetric::EngineOilTemperature,oilt,instance);
            publish(msg,DataMetric::EngineCoolantTemperature,coolt,instance);publish(msg,DataMetric::EngineAlternatorVoltage,voltage,instance);
            publish(msg,DataMetric::EngineFuelRate,rate,instance);publish(msg,DataMetric::EngineHours,hours,instance);
            publish(msg,DataMetric::EngineCoolantPressure,coolp,instance);publish(msg,DataMetric::EngineFuelPressure,fuelp,instance);
            if(load>=0&&load<=100)publish(msg,DataMetric::EngineLoad,load,instance);
            if(torque>=-100&&torque<=100)publish(msg,DataMetric::EngineTorque,torque,instance);
        }break;
    }
    case 127505:{unsigned char instance;tN2kFluidType fluid;double level,capacity;
        if(ParseN2kPGN127505(msg,instance,fluid,level,capacity)&&static_cast<uint8_t>(fluid)<7){
            if(level>=0&&level<=100)publish(msg,DataMetric::TankLevel,level,instance,fluid);
            publish(msg,DataMetric::TankCapacity,capacity,instance,fluid);
        }break;
    }
    case 128259:{unsigned char sid;double water,ground;tN2kSpeedWaterReferenceType ref;
        if(ParseN2kPGN128259(msg,sid,water,ground,ref)){
            const uint16_t raw_stw=static_cast<uint16_t>(msg.Data[1]) | (static_cast<uint16_t>(msg.Data[2])<<8);
            if(raw_stw<0xFFFDU && water!=N2kDoubleNA && std::isfinite(water))publish(msg,DataMetric::BoatSpeed,water);
            else n2k_sources_invalidate(DataMetric::BoatSpeed,msg.Source);
        }
        break;}
    case 128267:{unsigned char sid;double depth,offset,range;
        if(ParseN2kPGN128267(msg,sid,depth,offset,range)&&depth!=N2kDoubleNA)n2k_sources_publish(DataMetric::Depth,msg.Source,255,255,depth,HeadingReference::Unknown,offset!=N2kDoubleNA,offset);
        break;}
    case 128275:{uint16_t days;double seconds;uint32_t log,trip;
        if(ParseN2kPGN128275(msg,days,seconds,log,trip)&&trip!=N2kUInt32NA)publish(msg,DataMetric::TripDistance,trip);
        break;}
    case 129025:{double lat,lon;if(ParseN2kPGN129025(msg,lat,lon)){
        if(lat!=N2kDoubleNA&&std::abs(lat)<=90)publish(msg,DataMetric::Latitude,lat);
        if(lon!=N2kDoubleNA&&std::abs(lon)<=180)publish(msg,DataMetric::Longitude,lon);
    }break;}
    case 129026:{unsigned char sid;tN2kHeadingReference ref;double cog,sog;
        if(ParseN2kPGN129026(msg,sid,ref,cog,sog)){
            // The library only maps 0xFFFF to NA. 0xFFFD/0xFFFE are also
            // reserved status values, not 655.33/655.34 m/s (~1273.9 kn).
            const uint16_t raw_sog=static_cast<uint16_t>(msg.Data[4]) | (static_cast<uint16_t>(msg.Data[5])<<8);
            if(raw_sog<0xFFFDU && sog!=N2kDoubleNA && std::isfinite(sog))publish(msg,DataMetric::SpeedOverGround,sog);
            else n2k_sources_invalidate(DataMetric::SpeedOverGround,msg.Source);
            // Course has a physical range as well as an unavailable sentinel.
            if(reference(ref)!=HeadingReference::Unknown && cog!=N2kDoubleNA && std::isfinite(cog) && cog>=0 && cog<=6.283185307179586)
                publish(msg,DataMetric::CourseOverGround,cog,255,255,reference(ref));
            else n2k_sources_invalidate(DataMetric::CourseOverGround,msg.Source);
        }break;}
    case 129029:{unsigned char sid,sats,stations;uint16_t days,station;double seconds,lat,lon,alt,hdop,pdop,geoid,age;tN2kGNSStype type,station_type;tN2kGNSSmethod method;
        if(ParseN2kPGN129029(msg,sid,days,seconds,lat,lon,alt,type,method,sats,hdop,pdop,geoid,stations,station_type,station,age) && static_cast<unsigned>(method)>0 && static_cast<unsigned>(method)<=8){
            if(lat!=N2kDoubleNA&&std::abs(lat)<=90)publish(msg,DataMetric::Latitude,lat);
            if(lon!=N2kDoubleNA&&std::abs(lon)<=180)publish(msg,DataMetric::Longitude,lon);
            publish(msg,DataMetric::Altitude,alt);
        }break;
    }
    case 129283:{unsigned char sid;tN2kXTEMode mode;bool terminated;double xte;
        if(ParseN2kPGN129283(msg,sid,mode,terminated,xte)&&!terminated)publish(msg,DataMetric::CrossTrackError,xte);
        break;}
    case 129284:{unsigned char sid;double distance,eta,origin_bearing,bearing,lat,lon,vmg;tN2kHeadingReference ref;bool crossed,arrived;tN2kDistanceCalculationType calc;int16_t date;uint32_t origin,destination;
        if(ParseN2kPGN129284(msg,sid,distance,ref,crossed,arrived,calc,eta,date,origin_bearing,bearing,origin,destination,lat,lon,vmg)){
            publish(msg,DataMetric::DistanceToWaypoint,distance);publish(msg,DataMetric::WaypointBearing,bearing,255,255,reference(ref));publish(msg,DataMetric::WaypointVmg,vmg);
            targets[msg.Source]=destination;navigation_updated[msg.Source]=esp_timer_get_time();waypoint_name(msg);
        }break;
    }
    case 130306:{unsigned char sid;double speed,angle;tN2kWindReference ref;
        if(ParseN2kPGN130306(msg,sid,speed,angle,ref)){
            if(ref==N2kWind_Apparent || ref==N2kWind_True_boat || ref==N2kWind_True_water || ref==N2kWind_True_North || ref==N2kWind_Magnetic){
                const DataMetric speed_metric=ref==N2kWind_Apparent?DataMetric::ApparentWindSpeed:DataMetric::TrueWindSpeed;
                const DataMetric angle_metric=ref==N2kWind_Apparent?DataMetric::ApparentWindAngle:DataMetric::TrueWindAngle;
                if(speed!=N2kDoubleNA && std::isfinite(speed) && speed>=0)publish(msg,speed_metric,speed,255,ref);
                else n2k_sources_invalidate(speed_metric,msg.Source,255,ref);
                if(angle!=N2kDoubleNA && std::isfinite(angle) && angle>=0 && angle<=6.28318530717958647692)publish(msg,angle_metric,angle,255,ref);
                else n2k_sources_invalidate(angle_metric,msg.Source,255,ref);
            }
        }break;
    }
    case 130310:{unsigned char sid;double water,air,pressure;
        if(ParseN2kPGN130310(msg,sid,water,air,pressure)){temperature(msg,N2kts_SeaTemperature,255,water);temperature(msg,N2kts_OutsideTemperature,255,air);publish(msg,DataMetric::AtmosphericPressure,pressure);}break;}
    case 130311:{unsigned char sid;tN2kTempSource source;tN2kHumiditySource hsource;double temp,humidity,pressure;
        if(ParseN2kPGN130311(msg,sid,source,temp,hsource,humidity,pressure)){temperature(msg,source,255,temp);publish(msg,DataMetric::Humidity,humidity,255,hsource);publish(msg,DataMetric::AtmosphericPressure,pressure);}break;}
    case 130312:case 130316:{unsigned char sid,instance;tN2kTempSource source;double actual,set;
        const bool parsed=msg.PGN==130312?ParseN2kPGN130312(msg,sid,instance,source,actual,set):ParseN2kPGN130316(msg,sid,instance,source,actual,set);
        if(parsed)temperature(msg,source,instance,actual);
        break;}
    case 130313:{unsigned char sid,instance;tN2kHumiditySource source;double actual,set;
        if(ParseN2kPGN130313(msg,sid,instance,source,actual,set))publish(msg,DataMetric::Humidity,actual,instance,source);
        break;}
    case 130314:{unsigned char sid,instance;tN2kPressureSource source;double pressure;
        if(ParseN2kPGN130314(msg,sid,instance,source,pressure)&&source==N2kps_Atmospheric)publish(msg,DataMetric::AtmosphericPressure,pressure,instance,source);
        break;}
    default:break;
    }
}
