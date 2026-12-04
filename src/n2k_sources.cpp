#include "n2k_sources.hpp"
#include "psram_object.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

namespace {
constexpr size_t METRICS = static_cast<size_t>(DataMetric::Count);
constexpr size_t MAX_RECORDS = 192, MAX_DEVICES = 64;
constexpr uint16_t NO_RECORD = UINT16_MAX;
struct Record {
    bool used = false;
    DataMetric metric = DataMetric::None;
    N2kSourceChoice source{};
    InstrumentValue value{};
    int64_t updated = 0;
};
struct Device { bool used = false; uint8_t address = 255; uint64_t name = 0; std::array<char,33> model{}; };
struct Preferences {
    std::array<N2kSourceChoice, N2K_SOURCE_CHOICES + 1> sources{};
    DepthConfig depth{};
};
struct LiveSourceTables {
    std::array<Record,MAX_RECORDS> records{};
    std::array<Device,MAX_DEVICES> devices{};
};
PsramObject<LiveSourceTables> live_tables;
std::array<Record,MAX_RECORDS> &record_table(){return live_tables.get()->records;}
std::array<Device,MAX_DEVICES> &device_table(){return live_tables.get()->devices;}
std::array<uint16_t,METRICS> automatic = [] { std::array<uint16_t,METRICS> a{}; a.fill(NO_RECORD); return a; }();
N2kSourceChoice automatic_gps{};
Preferences preferences{};
struct DepthProfile { bool used = false; N2kSourceChoice source{}; DepthConfig config{}; };
std::array<DepthProfile,16> depth_profiles{};
StaticSemaphore_t mux_storage;
SemaphoreHandle_t mux=xSemaphoreCreateMutexStatic(&mux_storage);
bool initialized = false;
uint32_t display_context = 0;
bool ready(){return initialized && live_tables.get();}
using Bytes = std::array<uint8_t,460>;

Device *find_device(uint8_t address) {
    for(auto &d:device_table())if(d.used && d.address==address)return &d;
    return nullptr;
}
Device *device(uint8_t address) {
    Device *free = nullptr;
    for (auto &d : device_table()) { if (d.used && d.address == address) return &d; if (!d.used && !free) free = &d; }
    if (free) { free->used = true; free->address = address; }
    return free;
}
bool same_device(const N2kSourceChoice &a, const N2kSourceChoice &b) {
    return a.name ? a.name == b.name : a.address < 254 && a.address == b.address;
}
bool matches(const N2kSourceChoice &a, const N2kSourceChoice &b) {
    return same_device(a,b) && a.instance == b.instance && a.kind == b.kind;
}
bool temporary_source_exists(const N2kSourceChoice &source) {
    bool found=false;xSemaphoreTake(mux,portMAX_DELAY);
    for(const auto &r:record_table())if(r.used && !r.source.name && matches(source,r.source)){found=true;break;}
    xSemaphoreGive(mux);return found;
}
int64_t stale_us(DataMetric metric){return n2k_sources_is_depth(metric)?3000000:30000000;}
uint8_t choice_id(DataMetric metric, uint8_t field) {
    return n2k_sources_is_gps(metric) ? N2K_GPS_CHOICE : field;
}
uint16_t selected(DataMetric metric, uint8_t field) {
    if(n2k_sources_is_depth(metric))metric=DataMetric::Depth;
    const size_t m = static_cast<size_t>(metric);
    if (m >= METRICS) return NO_RECORD;
    const uint8_t id = choice_id(metric,field);
    const N2kSourceChoice choice = id <= N2K_GPS_CHOICE ? preferences.sources[id] : N2kSourceChoice{};
    const bool gps=n2k_sources_is_gps(metric);
    uint16_t current=(gps || choice.mode!=SourceChoiceMode::Automatic)?NO_RECORD:automatic[m];
    if (choice.mode != SourceChoiceMode::Automatic || gps) {
        const auto &target=choice.mode != SourceChoiceMode::Automatic?choice:automatic_gps;
        for(size_t i=0;i<record_table().size();++i) {
            const auto &r=record_table()[i];
            if(r.used && r.metric==metric && (gps?same_device(target,r.source):matches(target,r.source))) {current=i;break;}
        }
        if(choice.mode!=SourceChoiceMode::Automatic)return current;
    }
    const int64_t now=esp_timer_get_time();
    if(current==NO_RECORD || !record_table()[current].used || !record_table()[current].value.valid || now-record_table()[current].updated>=stale_us(metric)) {
        uint16_t best=current;
        for(size_t i=0;i<record_table().size();++i) {
            const auto &r=record_table()[i];
            if(!r.used || r.metric!=metric || !r.value.valid)continue;
            if(best==NO_RECORD || !record_table()[best].used || r.updated>record_table()[best].updated)best=i;
        }
        current=best;
        if(gps && current!=NO_RECORD)automatic_gps=record_table()[current].source;
        else if(!gps)automatic[m]=current;
    }
    return current;
}

bool fresh(const Record &r,int64_t now) {
    return r.used && r.value.valid && std::isfinite(r.value.value) &&
        now>=r.updated && now-r.updated<30000000;
}
// Called with mux held. Calculate only for automatic true-wind fields;
// never replace an explicitly selected instrument or publish onto the bus.
bool calculated_wind(DataMetric metric,uint8_t field,int64_t now,Record &out) {
    if(metric!=DataMetric::TrueWindSpeed && metric!=DataMetric::TrueWindAngle)return false;
    if(field<=N2K_GPS_CHOICE && preferences.sources[field].mode!=SourceChoiceMode::Automatic)return false;
    const uint16_t speed_index=selected(DataMetric::ApparentWindSpeed,255);
    const uint16_t stw_index=selected(DataMetric::BoatSpeed,255);
    if(speed_index==NO_RECORD || stw_index==NO_RECORD)return false;
    const Record &speed=record_table()[speed_index], &stw=record_table()[stw_index];
    if(!fresh(speed,now) || !fresh(stw,now) || speed.value.value<0 || stw.value.value<0)return false;
    const Record *angle=nullptr;
    for(const auto &r:record_table())
        if(r.used && r.metric==DataMetric::ApparentWindAngle && matches(speed.source,r.source)){angle=&r;break;}
    constexpr double TWO_PI=6.28318530717958647692;
    if(!angle || !fresh(*angle,now) || angle->value.value<0 || angle->value.value>TWO_PI)return false;
    // Wind angles describe where wind comes FROM; subtract forward boat speed
    // from the apparent wind's forward component (no SOG/COG substitution).
    const double x=speed.value.value*std::cos(angle->value.value)-stw.value.value;
    const double y=speed.value.value*std::sin(angle->value.value);
    const double tws=std::hypot(x,y);
    if(metric==DataMetric::TrueWindAngle && tws<0.005)return false; // Direction is undefined at calm.
    double twa=std::atan2(y,x);if(twa<0)twa+=TWO_PI;
    out=speed;out.metric=metric;out.source.kind=4; // True, water referenced.
    out.updated=std::min({speed.updated,angle->updated,stw.updated});
    out.value={};out.value.valid=true;
    out.value.value=metric==DataMetric::TrueWindSpeed?tws:twa;
    return true;
}

void label(const Record &r, size_t index, char *out, size_t capacity) {
    const Device *d = find_device(r.source.address);
    const char *model = d && d->name == r.source.name && d->model[0] ? d->model.data() : "N2K device";
    char instance[32]{};
    if ((r.metric >= DataMetric::EngineRpm && r.metric <= DataMetric::EngineTorque) || (r.metric >= DataMetric::EngineTrim && r.metric <= DataMetric::EngineInstantFuelRate)) std::snprintf(instance,sizeof(instance),"Engine %u",r.source.instance);
    else if (r.metric == DataMetric::TankLevel || r.metric == DataMetric::TankCapacity) {
        const char *fluid[] = {"Fuel","Water","Grey water","Live well","Oil","Sewage","Gasoline"};
        std::snprintf(instance,sizeof(instance),"%s tank %u",r.source.kind<7?fluid[r.source.kind]:"Fluid",r.source.instance);
    } else if (r.metric==DataMetric::TrueWindSpeed || r.metric==DataMetric::TrueWindAngle) {
        const char *wind=r.source.kind==0?"True north":r.source.kind==1?"Magnetic":r.source.kind==3?"True boat":"True water";
        std::snprintf(instance,sizeof(instance),"%s wind %u",wind,static_cast<unsigned>(index));
    } else if (r.source.instance != 255) std::snprintf(instance,sizeof(instance),"Sensor %u/type %u",r.source.instance,r.source.kind);
    else std::snprintf(instance,sizeof(instance),"%s %u",n2k_sources_is_gps(r.metric)?"GPS":r.metric==DataMetric::Depth?"Depth":"Source",static_cast<unsigned>(index));
    const unsigned maker_code=static_cast<unsigned>((r.source.name>>21)&0x7ff);
    const char *maker=nullptr;
    // Manufacturer assignments: CANboat's factual MANUFACTURER_CODE registry.
    switch(maker_code){case 229:maker="Garmin";break;case 1851:maker="Raymarine";break;
    case 135:maker="Airmar";break;case 137:maker="Maretron";break;case 273:maker="Actisense";break;
    case 275:maker="Navico";break;case 1857:maker="Simrad";break;case 1855:maker="Furuno";break;default:break;}
    char manufacturer[20];if(maker)std::snprintf(manufacturer,sizeof(manufacturer),"%s",maker);
    else if(r.source.name)std::snprintf(manufacturer,sizeof(manufacturer),"Maker %u",maker_code);
    else std::snprintf(manufacturer,sizeof(manufacturer),"Unknown maker");
    if(r.source.name)std::snprintf(out,capacity,"%s: %s %.16s [dev %u/addr %u]",instance,manufacturer,model,
        static_cast<unsigned>((r.source.name>>32)&255),r.source.address);
    else std::snprintf(out,capacity,"%s: %.16s [addr %u] (this boot)",instance,model,r.source.address);
}
void encode(Bytes &b,const Preferences &p) {
    b.fill(0);b[0]=1;size_t at=4;
    for(const auto &s:p.sources){
        b[at++]=static_cast<uint8_t>(s.mode);
        for(unsigned i=0;i<8;++i)b[at++]=static_cast<uint8_t>(s.name>>(i*8));
        b[at++]=s.address;b[at++]=s.instance;b[at++]=s.kind;
    }
    b[at++]=static_cast<uint8_t>(p.depth.reference);
    b[at++]=(p.depth.keel_set?1:0)|(p.depth.waterline_set?2:0);
    // ESP32 and supported host tests use IEEE-754 little-endian float32.
    std::memcpy(b.data()+at,&p.depth.transducer_to_keel_m,4);at+=4;
    std::memcpy(b.data()+at,&p.depth.transducer_to_waterline_m,4);
}
bool depth_valid(const DepthConfig &c) {
    return static_cast<uint8_t>(c.reference)<=3 && std::isfinite(c.transducer_to_keel_m) && std::isfinite(c.transducer_to_waterline_m) &&
        c.transducer_to_keel_m>=0 && c.transducer_to_keel_m<=100 && c.transducer_to_waterline_m>=0 && c.transducer_to_waterline_m<=100;
}
DepthConfig depth_for(const N2kSourceChoice &source) {
    for(const auto &p:depth_profiles)if(p.used && matches(p.source,source))return p.config;
    return preferences.depth;
}
using ProfileBytes=std::array<uint8_t,356>;
void load_profiles() {
    ProfileBytes bytes{};nvs_handle_t handle;size_t length=bytes.size();depth_profiles={};
    if(nvs_open("app",NVS_READONLY,&handle)!=ESP_OK)return;
    const esp_err_t error=nvs_get_blob(handle,"depth_src_v1",bytes.data(),&length);nvs_close(handle);
    if(error!=ESP_OK || length!=bytes.size() || bytes[0]!=1 || bytes[1] || bytes[2] || bytes[3])return;
    size_t at=4;
    for(auto &p:depth_profiles){
        const uint8_t mode=bytes[at++];
        for(unsigned i=0;i<8;++i)p.source.name|=static_cast<uint64_t>(bytes[at++])<<(i*8);
        p.source.address=bytes[at++];p.source.instance=bytes[at++];p.source.kind=bytes[at++];
        p.config.reference=static_cast<DepthReference>(bytes[at++]);const uint8_t flags=bytes[at++];
        p.config.keel_set=flags&1;p.config.waterline_set=flags&2;
        std::memcpy(&p.config.transducer_to_keel_m,bytes.data()+at,4);at+=4;
        std::memcpy(&p.config.transducer_to_waterline_m,bytes.data()+at,4);at+=4;
        p.used=mode==1 && !(flags&~3U) && p.source.name && p.source.name!=UINT64_MAX && depth_valid(p.config);
        p.source.mode=SourceChoiceMode::Name;
    }
}
bool persist(const Preferences &next) {
    Bytes bytes;encode(bytes,next);nvs_handle_t handle;
    if(nvs_open("app",NVS_READWRITE,&handle)!=ESP_OK)return false;
    esp_err_t error=nvs_set_blob(handle,"sources_v1",bytes.data(),bytes.size());
    if(error==ESP_OK)error=nvs_commit(handle);
    nvs_close(handle);if(error!=ESP_OK)return false;
    xSemaphoreTake(mux,portMAX_DELAY);preferences=next;++display_context;xSemaphoreGive(mux);return true;
}
}
bool n2k_sources_is_gps(DataMetric m) {
    return m==DataMetric::Latitude || m==DataMetric::Longitude || m==DataMetric::Position ||
           m==DataMetric::Altitude || m==DataMetric::SpeedOverGround || m==DataMetric::CourseOverGround;
}
bool n2k_sources_is_depth(DataMetric m) {
    return m==DataMetric::Depth || m==DataMetric::DepthTransducer || m==DataMetric::DepthBelowKeel || m==DataMetric::DepthWaterline || m==DataMetric::DepthSensorOffset;
}
bool n2k_sources_init() {
    if(initialized)return true;
    if(!live_tables.initialize())return false;
    initialized=true;n2k_sources_reset();preferences={};depth_profiles={};
    nvs_handle_t handle;const esp_err_t opened=nvs_open("app",NVS_READONLY,&handle);
    if(opened==ESP_ERR_NVS_NOT_FOUND)return true;
    if(opened!=ESP_OK)return false;
    Bytes bytes{};size_t size=bytes.size();const esp_err_t read=nvs_get_blob(handle,"sources_v1",bytes.data(),&size);nvs_close(handle);
    load_profiles();
    if(read!=ESP_OK || size!=bytes.size() || bytes[0]!=1 || bytes[1] || bytes[2] || bytes[3])return true;
    Preferences decoded{};size_t at=4;
    for(auto &s:decoded.sources){
        const uint8_t mode=bytes[at++];
        for(unsigned i=0;i<8;++i)s.name|=static_cast<uint64_t>(bytes[at++])<<(i*8);
        s.address=bytes[at++];s.instance=bytes[at++];s.kind=bytes[at++];
        if(mode==1 && s.name && s.name!=UINT64_MAX)s.mode=SourceChoiceMode::Name;
        else if(mode==2){s.mode=SourceChoiceMode::ThisBootAddress;s.address=255;s.name=0;}
        else s={};
    }
    decoded.depth.reference=static_cast<DepthReference>(bytes[at++]);const uint8_t flags=bytes[at++];
    decoded.depth.keel_set=flags&1;decoded.depth.waterline_set=flags&2;
    std::memcpy(&decoded.depth.transducer_to_keel_m,bytes.data()+at,4);at+=4;
    std::memcpy(&decoded.depth.transducer_to_waterline_m,bytes.data()+at,4);
    if(!depth_valid(decoded.depth))decoded.depth={};
    if(decoded.depth.reference==DepthReference::Keel || decoded.depth.reference==DepthReference::Waterline)decoded.depth.reference=DepthReference::Transducer;
    decoded.depth.keel_set=false;decoded.depth.waterline_set=false;
    decoded.depth.transducer_to_keel_m=0;decoded.depth.transducer_to_waterline_m=0;
    preferences=decoded;return true;
}
void n2k_sources_reset() {
    if(!live_tables.get())return;
    xSemaphoreTake(mux,portMAX_DELAY);++display_context;record_table()={};device_table()={};automatic.fill(NO_RECORD);automatic_gps={};
    for(auto &s:preferences.sources)if(s.mode==SourceChoiceMode::ThisBootAddress){s.address=255;s.name=0;}
    for(auto &p:depth_profiles)if(p.source.mode==SourceChoiceMode::ThisBootAddress)p.used=false;
    xSemaphoreGive(mux);
}
void n2k_sources_name(uint8_t address,uint64_t name) {
    if(!ready() || address>=254 || !name || name==UINT64_MAX)return;
    xSemaphoreTake(mux,portMAX_DELAY);
    Device *d=device(address);
    if(d){
        if(d->name && d->name!=name)d->model={};
        for(auto &other:device_table())if(&other!=d && other.used && other.name==name){d->model=other.model;other.address=255;}
        d->name=name;
        for(auto &s:preferences.sources)if(s.mode==SourceChoiceMode::ThisBootAddress && s.address==address){s.address=255;s.name=0;}
        for(auto &p:depth_profiles)if(p.used && p.source.mode==SourceChoiceMode::ThisBootAddress && p.source.address==address)p.used=false;
        for(auto &r:record_table())if(r.used && (r.source.name==name || (!r.source.name && r.source.address==address))){
            if(!r.source.name)r.value.valid=false; // Do not relabel historical unidentified values.
            r.source.name=name;r.source.address=address;r.source.mode=SourceChoiceMode::Name;
        }
        if(!automatic_gps.name && automatic_gps.address==address)automatic_gps.name=name;
    }
    xSemaphoreGive(mux);
}
void n2k_sources_model(uint8_t address,const char *model) {
    if(!ready() || address>=254 || !model)return;
    xSemaphoreTake(mux,portMAX_DELAY);Device *d=device(address);if(d)std::snprintf(d->model.data(),d->model.size(),"%s",model);xSemaphoreGive(mux);
}
void n2k_sources_publish(DataMetric metric,uint8_t address,uint8_t instance,uint8_t kind,double value,HeadingReference reference,bool offset_valid,double offset,const char *text) {
    if(!ready())return;
    const size_t m=static_cast<size_t>(metric);
    if(address>=254 || !m || m>=METRICS || !std::isfinite(value))return;
    const int64_t now=esp_timer_get_time();
    xSemaphoreTake(mux,portMAX_DELAY);
    Device *d=device(address);N2kSourceChoice source;
    source.name=d?d->name:0;source.address=address;source.instance=instance;source.kind=kind;
    source.mode=source.name?SourceChoiceMode::Name:SourceChoiceMode::ThisBootAddress;
    size_t index=record_table().size(),free=record_table().size();
    for(size_t i=0;i<record_table().size();++i){
        if(record_table()[i].used && now-record_table()[i].updated>=600000000) {
            for(auto &selected:automatic)if(selected==i)selected=NO_RECORD;
            record_table()[i]={};
        }
        if(record_table()[i].used && record_table()[i].metric==metric && matches(source,record_table()[i].source)){index=i;break;}
        if(!record_table()[i].used && free==record_table().size())free=i;
    }
    if(index==record_table().size())index=free;
    if(index<record_table().size()){
        Record &r=record_table()[index];r.used=true;r.metric=metric;r.source=source;r.updated=now;r.value={};
        r.value.valid=metric!=DataMetric::Depth || (value>=0 && value<=1000);
        r.value.value=value;r.value.heading_reference=reference;
        r.value.depth_offset_valid=offset_valid && std::isfinite(offset) && std::abs(offset)<=100;
        r.value.depth_offset_m=offset;
        if(text)std::snprintf(r.value.text.data(),r.value.text.size(),"%s",text);
        if(automatic[m]==NO_RECORD)automatic[m]=index;
        if(n2k_sources_is_gps(metric) && automatic_gps.address==255 && !automatic_gps.name)automatic_gps=source;
    }
    xSemaphoreGive(mux);
}
void n2k_sources_invalidate(DataMetric metric,uint8_t address,uint8_t instance,uint8_t kind) {
    if(!ready() || address>=254)return;
    xSemaphoreTake(mux,portMAX_DELAY);
    const Device *d=find_device(address);
    N2kSourceChoice source;source.name=d?d->name:0;source.address=address;
    source.instance=instance;source.kind=kind;
    for(auto &r:record_table())
        if(r.used && r.metric==metric && matches(source,r.source))r.value.valid=false;
    xSemaphoreGive(mux);
}
bool n2k_depth_adjust(const DepthConfig &c,double raw,bool valid,double offset,double &result) {
    if(!depth_valid(c) || !std::isfinite(raw) || raw<0 || raw>1000)return false;
    result=raw;
    switch(c.reference){
    case DepthReference::Transducer:break;
    case DepthReference::SensorOffset:if(!valid || !std::isfinite(offset))return false;result+=offset;break;
    case DepthReference::Keel:if(!c.keel_set)return false;result-=c.transducer_to_keel_m;break;
    case DepthReference::Waterline:if(!c.waterline_set)return false;result+=c.transducer_to_waterline_m;break;
    }
    return std::isfinite(result) && result<=1000;
}
bool n2k_sources_get(DataMetric metric,uint8_t field,InstrumentValue &out) {
    if(!ready()){out={};return false;}
    if(metric==DataMetric::Position) metric=DataMetric::Latitude;
    const int64_t now=esp_timer_get_time();Record copy;DepthConfig depth;bool handled=false;Record variation;
    xSemaphoreTake(mux,portMAX_DELAY);
    const uint16_t i=selected(metric,field);
    const uint8_t id=choice_id(metric,field);
    handled=(id<=N2K_GPS_CHOICE && preferences.sources[id].mode!=SourceChoiceMode::Automatic);
    if(i!=NO_RECORD){copy=record_table()[i];handled=true;}
    if(!fresh(copy,now) && calculated_wind(metric,field,now,copy))handled=true;
    const N2kSourceChoice target=copy.used?copy.source:(id<=N2K_GPS_CHOICE?preferences.sources[id]:N2kSourceChoice{});
    depth=depth_for(target);
    if(copy.used){
        for(const auto &r:record_table())if(r.used && r.metric==DataMetric::MagneticVariation && same_device(copy.source,r.source)){variation=r;break;}
        const auto &gps=preferences.sources[N2K_GPS_CHOICE].mode==SourceChoiceMode::Automatic?automatic_gps:preferences.sources[N2K_GPS_CHOICE];
        if(!variation.used)for(const auto &r:record_table())if(r.used && r.metric==DataMetric::MagneticVariation && same_device(gps,r.source)){variation=r;break;}
    }
    const uint32_t context=display_context;
    xSemaphoreGive(mux);
    if(metric==DataMetric::DepthTransducer)depth.reference=DepthReference::Transducer;
    else if(metric==DataMetric::DepthBelowKeel)depth.reference=DepthReference::Keel;
    else if(metric==DataMetric::DepthWaterline)depth.reference=DepthReference::Waterline;
    else if(metric==DataMetric::DepthSensorOffset)depth.reference=DepthReference::SensorOffset;
    out=copy.value;out.depth_reference=static_cast<uint8_t>(depth.reference);
    out.sample_us=copy.updated;out.display_context=context;
    out.source_identity=copy.source.name?copy.source.name:static_cast<uint64_t>(copy.source.address)+1;
    out.source_kind=copy.source.kind;out.source_instance=copy.source.instance;
    if(!copy.used)return handled;
    out.age_ms=static_cast<uint32_t>(std::max<int64_t>(0,now-copy.updated)/1000);
    out.stale=out.age_ms>=stale_us(metric)/1000;
    out.variation_valid=variation.used && variation.value.valid && now-variation.updated<30000000;
    out.variation_radians=variation.value.value;
    if(n2k_sources_is_depth(metric) && out.valid)out.valid=n2k_depth_adjust(depth,out.value,out.depth_offset_valid,out.depth_offset_m,out.value);
    return true;
}
size_t n2k_sources_options(DataMetric metric,N2kSourceOption *out,size_t capacity) {
    if(!ready())return 0;
    if(metric==DataMetric::Position)metric=DataMetric::Latitude;
    if(n2k_sources_is_depth(metric))metric=DataMetric::Depth;
    if(!out)return 0;
    const int64_t now=esp_timer_get_time();size_t count=0;
    xSemaphoreTake(mux,portMAX_DELAY);
    for(const auto &r:record_table()){
        if(!r.used || r.metric!=metric || count>=capacity)continue;
        out[count].choice=r.source;out[count].stale=now-r.updated>=stale_us(metric);
        label(r,count,out[count].label.data(),out[count].label.size());++count;
    }
    xSemaphoreGive(mux);return count;
}
void n2k_sources_label(DataMetric metric,uint8_t field,char *out,size_t capacity) {
    if(!out || !capacity)return;
    if(!ready()){std::snprintf(out,capacity,"Waiting for N2K source");return;}
    if(metric==DataMetric::Position)metric=DataMetric::Latitude;
    if(n2k_sources_is_depth(metric))metric=DataMetric::Depth;
    xSemaphoreTake(mux,portMAX_DELAY);const uint16_t i=selected(metric,field);const uint8_t id=choice_id(metric,field);
    Record calculated;
    if((i==NO_RECORD || !fresh(record_table()[i],esp_timer_get_time())) &&
       calculated_wind(metric,field,esp_timer_get_time(),calculated)){
        std::snprintf(out,capacity,"Calculated: apparent wind + STW");
        xSemaphoreGive(mux);return;
    }
    if(i!=NO_RECORD){size_t number=0;for(size_t j=0;j<i;++j)if(record_table()[j].used && record_table()[j].metric==metric)++number;label(record_table()[i],number,out,capacity);}
    else std::snprintf(out,capacity,"%s",id<=N2K_GPS_CHOICE && preferences.sources[id].mode!=SourceChoiceMode::Automatic?"Selected source unavailable":"Waiting for N2K source");
    xSemaphoreGive(mux);
}
N2kSourceChoice n2k_sources_choice(uint8_t id) {
    N2kSourceChoice choice;if(!ready())return choice;xSemaphoreTake(mux,portMAX_DELAY);if(id<=N2K_GPS_CHOICE)choice=preferences.sources[id];xSemaphoreGive(mux);return choice;
}
bool n2k_sources_save_choice(uint8_t id,const N2kSourceChoice &choice) {
    if(!ready() || id>N2K_GPS_CHOICE || static_cast<uint8_t>(choice.mode)>2)return false;
    if(choice.mode==SourceChoiceMode::Name && (!choice.name || choice.name==UINT64_MAX))return false;
    if(choice.mode==SourceChoiceMode::ThisBootAddress && (choice.address>=254 || !temporary_source_exists(choice)))return false;
    Preferences next;xSemaphoreTake(mux,portMAX_DELAY);next=preferences;xSemaphoreGive(mux);next.sources[id]=choice;
    return persist(next);
}
DepthConfig n2k_sources_depth(const N2kSourceChoice *source) { if(!ready())return {};xSemaphoreTake(mux,portMAX_DELAY);const DepthConfig copy=source?depth_for(*source):preferences.depth;xSemaphoreGive(mux);return copy; }
bool n2k_sources_save_depth(const DepthConfig &depth,const N2kSourceChoice *source) {
    if(!ready() || !depth_valid(depth))return false;
    if(source && static_cast<uint8_t>(source->mode)>2)return false;
    if(source && source->mode!=SourceChoiceMode::Automatic){
        if(source->mode==SourceChoiceMode::Name && (!source->name || source->name==UINT64_MAX))return false;
        if(source->mode==SourceChoiceMode::ThisBootAddress && (source->address>=254 || !temporary_source_exists(*source)))return false;
        std::array<DepthProfile,16> next;
        xSemaphoreTake(mux,portMAX_DELAY);next=depth_profiles;xSemaphoreGive(mux);
        auto slot=std::find_if(next.begin(),next.end(),[&](const DepthProfile &p){return p.used && matches(p.source,*source);});
        if(slot==next.end())slot=std::find_if(next.begin(),next.end(),[](const DepthProfile&p){return !p.used;});
        if(slot==next.end())return false;
        slot->used=true;slot->source=*source;slot->config=depth;
        ProfileBytes bytes{};bytes[0]=1;size_t at=4;
        for(const auto &p:next){
            bytes[at++]=p.used?static_cast<uint8_t>(p.source.mode):0;
            for(unsigned i=0;i<8;++i)bytes[at++]=static_cast<uint8_t>(p.source.name>>(i*8));
            bytes[at++]=p.source.address;bytes[at++]=p.source.instance;bytes[at++]=p.source.kind;
            bytes[at++]=static_cast<uint8_t>(p.config.reference);bytes[at++]=(p.config.keel_set?1:0)|(p.config.waterline_set?2:0);
            std::memcpy(bytes.data()+at,&p.config.transducer_to_keel_m,4);at+=4;
            std::memcpy(bytes.data()+at,&p.config.transducer_to_waterline_m,4);at+=4;
        }
        nvs_handle_t handle;if(nvs_open("app",NVS_READWRITE,&handle)!=ESP_OK)return false;
        esp_err_t error=nvs_set_blob(handle,"depth_src_v1",bytes.data(),bytes.size());if(error==ESP_OK)error=nvs_commit(handle);nvs_close(handle);
        if(error!=ESP_OK)return false;
        xSemaphoreTake(mux,portMAX_DELAY);depth_profiles=next;++display_context;xSemaphoreGive(mux);return true;
    }
    // Manual mounting distances belong to one physical sensor, not every source.
    if(depth.reference==DepthReference::Keel || depth.reference==DepthReference::Waterline || depth.keel_set || depth.waterline_set)return false;
    Preferences next;xSemaphoreTake(mux,portMAX_DELAY);next=preferences;xSemaphoreGive(mux);next.depth=depth;return persist(next);
}
