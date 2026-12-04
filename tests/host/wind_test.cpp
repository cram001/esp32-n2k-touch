#include "instrument_data.hpp"
#include "smartshunt_ble.hpp"
#include "n2k_instruments.hpp"
#include "n2k_sources.hpp"
#include "N2kMessages.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>

int64_t fake_time_us=1000000;
uint32_t N2kMillis(){return static_cast<uint32_t>(fake_time_us/1000);}
uint64_t N2kMillis64(){return static_cast<uint64_t>(fake_time_us/1000);}
SmartShuntData smartshunt_ble_get_data(size_t){return {};}
constexpr double PI=3.14159265358979323846;
void wind(double speed,double angle,tN2kWindReference ref=N2kWind_Apparent,uint8_t source=10){
    tN2kMsg m;SetN2kPGN130306(m,1,speed,angle,ref);m.Source=source;n2k_instruments_receive(m);
}
void stw(double speed){tN2kMsg m;SetN2kPGN128259(m,1,speed,N2kDoubleNA);m.Source=11;n2k_instruments_receive(m);}
InstrumentValue reading(DataMetric metric,uint8_t field=255){
    DataFieldSelection selection{};selection.metric=metric;return instrument_data_get(selection,field);
}
void expect(DataMetric metric,double expected,uint8_t field=255){
    const auto v=reading(metric,field);assert(v.valid && !v.stale);assert(std::abs(v.value-expected)<0.02);
}
void unavailable(DataMetric metric,uint8_t field=255){
    const auto v=reading(metric,field);assert(!v.valid || v.stale);
    char number[40],unit[16];DataFieldSelection selection{};selection.metric=metric;
    instrument_format_value(selection,UnitsSettings{},v,number,sizeof(number),unit,sizeof(unit));
    assert(std::strcmp(number,"--")==0);
}
int main(){
    assert(n2k_sources_init());assert(n2k_instruments_init());
    // Apparent data alone, and GPS speed alone, cannot produce water-referenced true wind.
    wind(10,PI/2);unavailable(DataMetric::TrueWindSpeed);unavailable(DataMetric::TrueWindAngle);
    tN2kMsg m;SetN2kPGN129026(m,1,N2khr_true,0,6);m.Source=12;n2k_instruments_receive(m);
    unavailable(DataMetric::TrueWindSpeed);
    stw(6);expect(DataMetric::TrueWindSpeed,std::sqrt(136));expect(DataMetric::TrueWindAngle,std::atan2(10,-6));
    char label[80];n2k_sources_label(DataMetric::TrueWindSpeed,255,label,sizeof(label));
    assert(std::strstr(label,"Calculated"));
    // Starboard/port and head/tail wind use the correct FROM-vector signs.
    wind(10,3*PI/2);expect(DataMetric::TrueWindAngle,2*PI+std::atan2(-10,-6));
    wind(10,0);expect(DataMetric::TrueWindSpeed,4);expect(DataMetric::TrueWindAngle,0);
    wind(10,PI);expect(DataMetric::TrueWindSpeed,16);expect(DataMetric::TrueWindAngle,PI);
    // Zero STW: AWS=TWS and AWA=TWA. No true wind while moving: TWS=0, no direction.
    stw(0);wind(10,PI/2);expect(DataMetric::TrueWindSpeed,10);expect(DataMetric::TrueWindAngle,PI/2);
    stw(6);wind(6,0);expect(DataMetric::TrueWindSpeed,0);unavailable(DataMetric::TrueWindAngle);
    // Independent NA fields invalidate old samples rather than sustaining an old calculation.
    wind(10,PI/2);wind(N2kDoubleNA,PI/2);unavailable(DataMetric::TrueWindSpeed);
    wind(10,N2kDoubleNA);unavailable(DataMetric::TrueWindAngle);
    wind(10,PI/2);stw(N2kDoubleNA);unavailable(DataMetric::TrueWindSpeed);stw(6);
    // Expiry applies to every input, not only the latest apparent packet.
    fake_time_us+=30000000;wind(10,PI/2);unavailable(DataMetric::TrueWindSpeed);
    stw(6);expect(DataMetric::TrueWindSpeed,std::sqrt(136));
    fake_time_us+=30000000;stw(6);unavailable(DataMetric::TrueWindSpeed);
    // Angles from another sensor cannot be mixed with the selected apparent speed.
    n2k_sources_reset();wind(10,N2kDoubleNA);wind(N2kDoubleNA,PI/2,N2kWind_Apparent,13);stw(6);
    unavailable(DataMetric::TrueWindSpeed);
    n2k_sources_reset();wind(10,PI/2);stw(6);
    // All four supported native true-wind references retain priority.
    for(auto ref:{N2kWind_True_North,N2kWind_Magnetic,N2kWind_True_boat,N2kWind_True_water}){
        n2k_sources_reset();wind(10,PI/2);stw(6);wind(12.34,1.2,ref,14);
        expect(DataMetric::TrueWindSpeed,12.34);expect(DataMetric::TrueWindAngle,1.2);
    }
    // Explicit source selections are never replaced by calculated data.
    N2kSourceOption options[4];assert(n2k_sources_options(DataMetric::TrueWindSpeed,options,4)==1);
    assert(n2k_sources_save_choice(0,options[0].choice));
    wind(N2kDoubleNA,N2kDoubleNA,N2kWind_True_water,14);
    unavailable(DataMetric::TrueWindSpeed,0);
    expect(DataMetric::TrueWindSpeed,std::sqrt(136)); // Automatic may calculate.
    assert(n2k_sources_save_choice(0,N2kSourceChoice{}));
    expect(DataMetric::TrueWindSpeed,std::sqrt(136),0);
    // A new native update takes over immediately; truncated frames do not overwrite it.
    wind(13,1,N2kWind_True_water,14);expect(DataMetric::TrueWindSpeed,13);
    SetN2kPGN130306(m,1,20,2,N2kWind_True_water);m.Source=14;m.DataLen=3;n2k_instruments_receive(m);
    expect(DataMetric::TrueWindSpeed,13);
    fake_time_us+=30000000;wind(10,PI/2);stw(6);
    expect(DataMetric::TrueWindSpeed,std::sqrt(136)); // Stale native yields to fresh calculation.
    puts("PASS: native wind references, STW vector calculation, zero STW, calm, NA, stale inputs, source pairing and explicit selection");
}
