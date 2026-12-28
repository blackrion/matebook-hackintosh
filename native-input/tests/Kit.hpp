// SPDX-License-Identifier: MIT
// Single-threaded IOKit boundary for the owner. No kernel calls or live devices.
#pragma once
#include "../hw/MeteorLake.hpp"
#include <map>
#include <string>
#define OSDeclareDefaultStructors(...)
#define OSDefineMetaClassAndStructors(...)
#define KMOD_EXPLICIT_DECL(...)
#define OSDynamicCast(type,p) dynamic_cast<type *>(p)
#define OSSafeReleaseNULL(p) do { if (p) (p)->release(); (p)=nullptr; } while (0)
using IOReturn=int;
using UInt32=unsigned;
using IOOptionBits=unsigned;
using IOHIDReportType=int;
constexpr int kIOHIDReportTypeOutput=42,kIOHIDReportTypeFeature=43,kIOReturnUnsupported=44,kIOReturnError=45;
enum { kIOReturnSuccess=0, IOPMAckImplied=0, kIOReturnNoMemory=1, kIOReturnBadArgument,
       kIODirectionNone,kIOHIDReportTypeInput,kIOServiceSynchronous,kIOPMPowerOn,kIOPMDeviceUsable };
struct IOPMPowerState { unsigned fields[12]; };
static uint64_t clockNs;
inline void IOSleep(unsigned ms){assert(ms==10);clockNs+=ms*1000000ull;}
static uint64_t mach_absolute_time() {return clockNs;}
struct OSObject {
    inline static int live=0;
    OSObject(){++live;}
    virtual ~OSObject(){--live;}
    unsigned refs=1;
    virtual void free(){}
    void release(){if (!--refs) {free();delete this;}}
};
struct OSNumber : OSObject {
    uint64_t value;
    void setValue(uint64_t v){value=v;}
    static OSNumber *withNumber(uint64_t v,int){auto *n=new OSNumber; n->value=v; return n;}
};
struct OSArray : OSObject {
    std::vector<OSNumber *> values;
    static OSArray *withCapacity(unsigned){return new OSArray;}
    bool setObject(OSNumber *n){++n->refs;values.push_back(n);return true;}
    ~OSArray(){for (auto *n:values) n->release();}
};
struct OSString : OSObject {
    const char *value;
    static OSString *withCString(const char *s){auto *v=new OSString;v->value=s;return v;}
};
struct OSDictionary : OSObject {
    std::map<std::string,std::string> values;
    static OSDictionary *withCapacity(unsigned){return new OSDictionary;}
    bool setObject(const char *k,OSNumber *n){values[k]=std::to_string(n->value);return true;}
    void setObject(const char *k,OSString *s){values[k]=s->value;}
};
struct IOMemoryMap : OSObject {
    flmh::Registers hooks;
    uint64_t address,size;
    IOMemoryMap(flmh::Registers io,uint64_t a,uint64_t n):hooks(io),address(a),size(n){}
    uint64_t getPhysicalAddress(){return address;}
    uint64_t getLength(){return size;}
};
static flmh::Registers controllerIO,padIO;
static bool occupied;
struct IOService : OSObject {
    std::map<std::string,std::string> diag;
    unsigned snapshots=0;
    bool setProperty(const char *name,OSDictionary *d){
        assert(!strcmp(name,"FLMHKeyboardStats") || !strcmp(name,"FLMHDiag") || !strcmp(name,"FLMHStats"));
        diag=d->values;
        ++snapshots;
        return true;
    }
    OSArray *historyProperty=nullptr;
    bool setProperty(const char *name,OSArray *a){
        assert(!strcmp(name,"FLMHUnknownScans"));
        historyProperty=a;
        return true;
    }
    IOService *owner=nullptr;
    bool pm=false,ps2=false;
    inline static IOService *pad=nullptr;
    inline static IOService *keyboard=nullptr;
    virtual int message(unsigned,IOService *,void *){return 1;}
    bool metaCast(const char *n){return this==keyboard && !strcmp(n,"FLMHKeyboard");}
    static OSObject *serviceMatching(const char *n){assert(!strcmp(n,"FLMHLpss"));return new OSObject;}
    ~IOService(){assert(!owner && !pm);}
    virtual bool start(IOService *){return true;}
    virtual void stop(IOService *){}
    virtual int setPowerState(unsigned long,IOService *){return 0;}
    bool open(IOService *p){assert(!owner);owner=p;return true;}
    bool isOpen(IOService *p){return p==owner;}
    void close(IOService *p){assert(isOpen(p));owner=nullptr;}
    IOService *getClient(){return occupied ? this : nullptr;}
    static OSObject *nameMatching(const char *n){assert(!strcmp(n,"INTC1083"));return new OSObject;}
    inline static bool gpioTimeout=false;
    static IOService *waitForMatchingService(OSObject *match,uint64_t timeout) {
        assert(match && timeout==5000000000ULL);
        return gpioTimeout ? nullptr : new IOService;
    }
    static IOService *copyMatchingService(OSObject *){
        if (!pad) return new IOService;
        ++pad->refs;
        return pad;
    }
    IOMemoryMap *mapDeviceMemoryWithIndex(int n){
        assert(owner && !n);
        return new IOMemoryMap(padIO,0xe0d10000,65536);
    }
    void PMinit(){pm=true;}
    void PMstop(){assert(pm);pm=false;}
    void joinPMtree(IOService *p){assert(p->pm);}
    int registerPowerDriver(IOService *p,IOPMPowerState *,int n){assert(pm && p==this && n==2);return 0;}
    bool init(){return true;}
    bool attach(IOService *){return true;}
    void detach(IOService *){}
    void registerService(){}
    void terminate(int){}
};
struct IOPCIDevice : IOService {
    bool enabled=false;
    bool stuck=false;
    unsigned pmcsr=0,writes=0;
    uint64_t readyAt=0;
    unsigned d3Reads=0;
    unsigned configRead16(uint8_t off){
        assert(clockNs>=readyAt && (off==4 || off==0x84));
        if (off==0x84 && d3Reads && !(pmcsr&3)) {
            --d3Reads;
            return pmcsr|3;
        }
        return off==4 ? enabled*2 : pmcsr;
    }
    void configWrite16(uint8_t off,uint16_t value){
        assert(off==0x84 && pmcsr!=0xffff && (pmcsr&3) && value==(pmcsr&~0x8003u));
        ++writes;
        enabled=false; // model loss of memory decoding during transition
        if (!stuck) pmcsr=value|(pmcsr&0x8000);
        readyAt=clockNs+10000000;
    }
    unsigned findPCICapability(uint8_t id,uint8_t *off){assert(id==1);*off=0x80;return 1;}
    unsigned getDeviceNumber(){return 0x15;}
    unsigned getFunctionNumber(){return 0;}
    bool setMemoryEnable(bool v){assert(clockNs>=readyAt);bool old=enabled;enabled=v;return old;}
    IOMemoryMap *mapDeviceMemoryWithRegister(unsigned n){
        assert(owner && enabled && n==16);
        return new IOMemoryMap(controllerIO,0x4019290000,4096);
    }
};
struct IOBufferMemoryDescriptor : OSObject {
    inline static unsigned allocations=0;
    Bytes bytes;
    size_t getLength(){return bytes.size();}
    void setLength(unsigned n){bytes.resize(n);}
    size_t writeBytes(unsigned i,const void *p,unsigned n){
        assert(i+n<=bytes.size()); memcpy(bytes.data()+i,p,n); return n;
    }
    size_t readBytes(unsigned i,void *p,unsigned n){
        assert(i+n<=bytes.size()); memcpy(p,bytes.data()+i,n); return n;
    }
    static IOBufferMemoryDescriptor *withBytes(const uint8_t *p,unsigned n,int){
        ++allocations;
        auto *b=new IOBufferMemoryDescriptor;
        b->bytes.assign(p,p+n);
        return b;
    }
};
using IOMemoryDescriptor=IOBufferMemoryDescriptor;
static void receive(const Bytes &);
struct IOHIDDevice : IOService {
    virtual OSString *newTransportString() const=0;
    inline static IOHIDDevice *trackpad=nullptr;
    virtual int getReport(IOMemoryDescriptor *,int,unsigned){return 1;}
    virtual OSString *newManufacturerString() const{return nullptr;}
    virtual int setReport(IOMemoryDescriptor *,int,unsigned){return 1;}
    virtual OSNumber *newVendorIDNumber() const{return nullptr;}
    virtual OSNumber *newProductIDNumber() const{return nullptr;}
    virtual OSNumber *newVersionNumber() const{return nullptr;}
    virtual OSNumber *newLocationIDNumber() const{return nullptr;}
    virtual OSNumber *newReportIntervalNumber() const{return nullptr;}
    virtual OSString *newProductString() const{return nullptr;}
    virtual int newReportDescriptor(IOMemoryDescriptor **) const=0;
    bool start(IOService *) override {
        IOMemoryDescriptor *b=nullptr;
        assert(!newReportDescriptor(&b));
        if (b->bytes.at(3)==2) {
            auto check=[](OSNumber *n,uint64_t v){assert(n && n->value==v); n->release();};
            check(newVendorIDNumber(),1452);
            check(newProductIDNumber(),641);
            check(newVersionNumber(),2052);
            check(newLocationIDNumber(),339738624);
            check(newReportIntervalNumber(),8000);
            checkDescriptor(b->bytes);
            trackpad=this;
            auto *product=newProductString(),*maker=newManufacturerString();
            assert(!strcmp(product->value,"Magic Trackpad 2") && !strcmp(maker->value,"Apple Inc."));
            product->release(); maker->release();
        }
        else {
            assert(b->bytes.at(1)==1 && b->bytes.at(3)==6);
            auto *vendor=newVendorIDNumber(),*product=newProductIDNumber();
            auto *label=newProductString(),*maker=newManufacturerString();
            assert(vendor->value==0x464c && product->value==0x4d48);
            assert(!strcmp(label->value,"FLMH Built-in Keyboard") && !strcmp(maker->value,"Hacktion"));
            vendor->release(); product->release(); label->release(); maker->release();
            keyboard=this;
        }
        b->release();
        return true;
    }
    inline static int rejectID=-1;
    int handleReport(IOMemoryDescriptor *b,int kind){
        assert(kind==kIOHIDReportTypeInput);
        if (b->bytes.at(0)==rejectID) {rejectID=-1; return 1;}
        receive(b->bytes);
        return 0;
    }
};
struct IOWorkLoop : OSObject {
    int sources=0;
    ~IOWorkLoop(){assert(!sources);}
    static IOWorkLoop *workLoop(){return new IOWorkLoop;}
    inline static int failAt=-1;
    int addEventSource(OSObject *){
        if (sources==failAt) return 1;
        ++sources;
        return 0;
    }
    void removeEventSource(OSObject *){--sources;}
    template<typename F> int runAction(F f,OSObject *p,void *arg){return f(p,arg,nullptr,nullptr,nullptr);}
};
struct IOInterruptEventSource : OSObject {
    inline static IOInterruptEventSource *source=nullptr;
    OSObject *target;
    bool enabled=false;
    using Action=void (*)(OSObject *,IOInterruptEventSource *,int);
    Action action;
    static IOInterruptEventSource *interruptEventSource(OSObject *p,Action f,IOService *port,int index){
        assert(port->isOpen(static_cast<IOService *>(p)) && !index);
        source=new IOInterruptEventSource;
        source->target=p;
        source->action=f;
        return source;
    }
    void enable(){enabled=true;}
    void disable(){enabled=false;}
    void fire(){assert(enabled);action(target,this,1);}
    ~IOInterruptEventSource(){assert(!enabled);source=nullptr;}
};
struct IOTimerEventSource : OSObject {
    inline static IOTimerEventSource *source=nullptr;
    OSObject *target;
    bool armed=false;
    using Action=void (*)(OSObject *,IOTimerEventSource *);
    Action action;
    static IOTimerEventSource *timerEventSource(OSObject *p,Action f){
        source=new IOTimerEventSource;
        source->target=p;
        source->action=f;
        return source;
    }
    int delay=0;
    void setTimeoutMS(int ms){delay=ms;armed=true;}
    void cancelTimeout(){armed=false;}
    void fire(){assert(armed);clockNs+=delay*1000000ull;armed=false;action(target,this);}
    ~IOTimerEventSource(){assert(!armed);source=nullptr;}
};
