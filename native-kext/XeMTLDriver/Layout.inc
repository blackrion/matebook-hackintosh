// SPDX-License-Identifier: MIT
// Fixed-function encoders and archives have narrower resource ABIs than
// nm_encode. Select them by decoded AIR arguments, never by symbol spelling.
static BOOL argAt(const nm_air_module_t *m,unsigned i,nm_air_arg_kind_t kind,unsigned slot) {
    return i<m->arg_count && m->args[i].kind==kind && m->args[i].buffer_index==slot;
}
static BOOL bufferAt(const nm_air_module_t *m,unsigned i,unsigned slot,unsigned bytes,BOOL write) {
    return argAt(m,i,NM_ARG_BUFFER,slot) && m->args[i].buffer_size==bytes &&
           m->args[i].writable==write && !m->args[i].indirect_buffer;
}
static BOOL vectorABI(const nm_air_module_t *m) {
    return m->arg_count==4 && bufferAt(m,0,0,4,NO) && bufferAt(m,1,1,4,NO) &&
           bufferAt(m,2,2,4,YES) && argAt(m,3,NM_ARG_THREAD_POSITION_IN_GRID,0);
}
static BOOL constantABI(const nm_air_module_t *m) {
    return m->specialization && m->arg_count==2 && bufferAt(m,0,0,4,YES) &&
           argAt(m,1,NM_ARG_THREAD_POSITION_IN_GRID,0);
}
