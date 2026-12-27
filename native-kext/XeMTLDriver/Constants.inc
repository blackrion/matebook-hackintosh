// SPDX-License-Identifier: MIT
// 25G342 Metal DSC. Copy the indexed values immediately. Never parse the
// rounded description or retain mutable MTLFunctionConstantValues storage.
@protocol XeIndexedValue
- (NSUInteger)index;
- (MTLDataType)dataType;
- (const void *)data;
@end
@interface MTLFunctionConstantValues (XeReadback)
- (NSArray<id<XeIndexedValue>> *)newIndexedConstantArray;
- (NSArray *)newNamedConstantArray;
@end

static XeMTLFunction *specialize(XeMTLFunction *base, MTLFunctionConstantValues *values) {
    if (!base || ![values respondsToSelector:@selector(newIndexedConstantArray)] ||
        ![values respondsToSelector:@selector(newNamedConstantArray)] ||
        [values newNamedConstantArray].count) return nil;
    NSArray *items = [[values newIndexedConstantArray] sortedArrayUsingComparator:
        ^NSComparisonResult(id<XeIndexedValue> a, id<XeIndexedValue> b) {
            return [@(a.index) compare:@(b.index)];
        }];
    NSMutableData *data = [NSMutableData data];
    for (id<XeIndexedValue> item in items) {
        if (item.index > UINT16_MAX || !item.data) return nil;
        nm_func_const_t c = {.index=(uint32_t)item.index};
        switch (item.dataType) {
            case MTLDataTypeBool: c.type=NM_FC_BOOL; break;
            case MTLDataTypeUInt: c.type=NM_FC_U32; break;
            case MTLDataTypeInt: c.type=NM_FC_I32; break;
            case MTLDataTypeFloat: c.type=NM_FC_F32; break;
            default: return nil;
        }
        memcpy(c.bits,item.data,c.type==NM_FC_BOOL ? 1 : 4);
        for (size_t i=0;i<base->_air.constant_count;++i) {
            nm_fc_decl decl=base->_air.constants[i];
            if (decl.index==c.index && decl.type!=c.type) return nil;
        }
        [data appendBytes:&c length:sizeof(c)];
    }
    XeMTLFunction *fn = [XeMTLFunction new];
    fn->_values = [data copy];
    fn->_spec = (nm_specialization){fn->_values.bytes,items.count};
    fn->_bitcode = base->_bitcode;
    fn->_system = base->_system;
    char msg[512]={};
    if (!nm_valid_specialization(&fn->_spec) ||
        !nm_air_bc_decode(fn->_bitcode.bytes,fn->_bitcode.length,base->_air.kernel_name,&fn->_air,msg,sizeof(msg)))
        return nil;
    fn->_air.specialization = &fn->_spec;
    NSMutableData *key = [base->_key mutableCopy];
    [key appendData:data];
    fn->_key = digest(key);
    return fn;
}
