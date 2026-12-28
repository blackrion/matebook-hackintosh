// SPDX-License-Identifier: MIT
// Exercise the IOHIDDevice boundary with the V2 caller's ID and length rules.
static void handshake(IOHIDDevice *hid) {
    assert(hid);
    IOMemoryDescriptor buf;
    auto get=[&](unsigned id,unsigned n) {
        buf.bytes.assign(n,0xaa);
        return hid->getReport(&buf,kIOHIDReportTypeFeature,0x100|id);
    };
    auto set=[&](Bytes query) {
        buf.bytes=query;
        return hid->setReport(&buf,kIOHIDReportTypeFeature,0x101);
    };
    assert(get(1,5)==kIOReturnUnsupported); // no stale selector after wake
    assert(get(0xdb,513)==kIOReturnUnsupported && buf.bytes==Bytes(513,0xaa));
    assert(set({1,0xfe})==kIOReturnUnsupported);
    assert(set({1})==kIOReturnBadArgument && set({2,0xd1})==kIOReturnBadArgument);
    assert(hid->setReport(&buf,kIOHIDReportTypeFeature,0xfe)==kIOReturnUnsupported);
    assert(hid->getReport(nullptr,kIOHIDReportTypeFeature,0xd9)==kIOReturnBadArgument);
    assert(hid->getReport(&buf,kIOHIDReportTypeInput,0xd9)==kIOReturnUnsupported);
    const Bytes expected[]={
        {0xd1,129},{0xd3,1,22,30,3,0x95,0,0,0,0x62,5,0,0},
        {0xd0,2,1,0,20,1,0,30,0,2,20,2,1,14,2,0},
        {0xa1,0,0,5,0,0xfc,1},
        {0xd9,0xf0,0x2d,0,0,0x2f,0x1b,0,0,0x44,0xe3,0x52,0xff,0xbd,0x1e,0xe4,0x26},
        {0x7f,0,0}
    };
    for (const auto &wire:expected) {
        uint8_t id=wire[0],n=uint8_t(wire.size()-1);
        assert(!set({1,id}) && !get(1,5) && buf.bytes==Bytes({1,id,0,n,0}));
        assert(get(id,n)==kIOReturnBadArgument && buf.bytes==Bytes(n,0xaa));
        assert(!get(id,n+1) && buf.bytes==wire);
        assert(!get(id,513) && buf.bytes==wire);
        assert(hid->setReport(&buf,kIOHIDReportTypeFeature,id)==kIOReturnUnsupported);
    }
}
