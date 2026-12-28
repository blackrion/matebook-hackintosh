// SPDX-License-Identifier: MIT
#pragma once

// Keep scalar sizes constant across inlined AIR size queries and integer casts.
static bool scalar_uint(nir_def *d, uint64_t *value) {
    if (!d || d->num_components!=1 || nir_def_instr(d)->type!=nir_instr_type_load_const) return false;
    *value=nir_const_value_as_uint(nir_def_as_load_const(d)->value[0],d->bit_size);
    return true;
}

#define COOP "__tensorops_impl_matmul2d_op_cooperative_tensor_"

// Four adjacent columns per lane, eight rows per subgroup tile.
// Metal's 8x8 lane permutation is shared with the packed RHS loader.
static nir_def *tensor_coord(nir_builder *b,nir_def *idx,unsigned cols,unsigned rows,unsigned threads) {
    // When the accumulator holds fewer than four scalars per thread
    // (or a partial tile group), use a dense, bijective thread-major
    // assignment. Both the dot product and coordinate query use it.
    if (cols*rows%(threads*4)) {
        nir_def *thread=nir_iand_imm(b,nir_load_local_invocation_index(b),threads-1);
        nir_def *linear=nir_iadd(b,nir_imul_imm(b,idx,threads),thread);
        return nir_vec2(b,nir_umod_imm(b,linear,cols),nir_udiv_imm(b,linear,cols));
    }
    nir_def *lane=nir_load_subgroup_invocation(b);
    nir_def *tile=nir_iadd(b,nir_imul_imm(b,nir_ushr_imm(b,idx,2),threads/32),
        nir_iand_imm(b,nir_ushr_imm(b,nir_load_local_invocation_index(b),5),threads/32-1));
    nir_def *pair=nir_ior(b,nir_iand_imm(b,lane,1),nir_iand_imm(b,nir_ushr_imm(b,lane,2),2));
    nir_def *row=nir_ior(b,nir_iand_imm(b,nir_ushr_imm(b,lane,1),3),
                        nir_iand_imm(b,nir_ushr_imm(b,lane,2),4));
    nir_def *x=nir_iadd(b,nir_imul_imm(b,nir_umod_imm(b,tile,cols/16),16),
                        nir_iadd(b,nir_imul_imm(b,pair,4),nir_iand_imm(b,idx,3)));
    nir_def *y=nir_iadd(b,row,nir_imul_imm(b,nir_udiv_imm(b,tile,cols/16),8));
    return nir_vec2(b,x,y);
}

static bool cooperative(nir_builder *b, const nm_bc_inst_t *op, const char *fn,
                        frame *local, nir_def **result) {
    nir_def **v=local->v;
    storage *mem=local->mem;
    uint64_t p[8];
    if (op->count<12 || b->shader->info.workgroup_size[0]%32) return false;
    for (unsigned i=0;i<8;i++)
        if (!scalar_uint(v[op->ids[i]],&p[i])) return false;
    if (p[0]>2 || p[4] || p[5]>1 || p[6] || p[7]!=1) return false;
    for (unsigned i=1;i<=3;i++) if (!p[i] || p[i]>512 || p[i]%(i==1 && p[0]==2 ? 8 : 16)) return false;
    bool size=!strcmp(fn,"data_size"), coord=!strcmp(fn,"get_coordinate");
    bool elements=!strcmp(fn,"num_elements"), init=!strcmp(fn,"init");
    unsigned type_index=(size ? 8 : coord ? 13 : (elements || init) ? 9 : 10)+p[0];
    if (type_index>=op->count) return false;
    uint64_t type;
    // num_elements carries only the two input types. The supported
    // cooperative matmul ABI always accumulates into float.
    if (elements && p[0]==2) type=0x10000020;
    else if (!scalar_uint(v[op->ids[type_index]],&type)) return false;
    unsigned bytes;
    switch ((uint32_t)type) {
    case 0x10000020: bytes=4; break;
    case 0x10000010: case 0x90000010: bytes=2; break;
    default: return false;
    }
    unsigned cols=p[0]==0 ? p[3] : p[2], rows=p[0]==1 ? p[3] : p[1];
    if (p[0]<2 && p[4+p[0]]) { unsigned t=cols; cols=rows; rows=t; }
    uint64_t threads=32;
    if (strcmp(fn,"get_element_pointer") &&
        (!scalar_uint(v[op->ids[coord ? 12 : op->count-1]],&threads) ||
         (threads!=32 && threads!=64 && threads!=128))) return false;
    if (cols*rows%threads || (p[0]!=2 && cols*rows%(threads*4))) return false;
    unsigned count=cols*rows/threads;
    b->shader->info.min_subgroup_size=b->shader->info.max_subgroup_size=32;
    if (size && op->count==12) {
        *result=nir_imm_int64(b,count*bytes);
        return true;
    }
    unsigned id=op->ids[8];
    if (!mem[id].temp || !v[id] || v[id]->bit_size!=64 ||
        (strcmp(fn,"get_element_pointer") && glsl_get_length(mem[id].temp->type)*4<count*bytes)) return false;
    if (init && op->count==13) {
        // A freshly constructed accumulator starts at zero.
        for (unsigned i=0;i<count*bytes/4;i++)
            nir_store_array_var(b,mem[id].temp,nir_imm_int(b,i),nir_imm_int(b,0),1);
        return true;
    }
    if (elements && op->count==12) {
        *result=nir_imm_intN_t(b,count,16);
        return true;
    }
    nir_def *idx=v[op->ids[9]];
    if (!idx || idx->num_components!=1 || idx->bit_size!=16) return false;
    idx=nir_u2u32(b,idx);
    if (!strcmp(fn,"is_valid_element") && op->count==14) {
        *result=nir_ult_imm(b,idx,count);
        return true;
    }
    if (!strcmp(fn,"get_element_pointer") && op->count==13) {
        // -1 requests the complete backing fragment for the matmul call.
        idx=nir_bcsel(b,nir_ieq_imm(b,idx,65535),nir_imm_int(b,0),idx);
        *result=nir_iadd(b,v[id],nir_u2u64(b,nir_imul_imm(b,idx,bytes)));
        mem[op->dst_val]=mem[id];
        mem[op->dst_val].stack_offset=UINT32_MAX;
        mem[op->dst_val].rows=rows;
        mem[op->dst_val].cols=cols;
        mem[op->dst_val].depth=p[3];
        mem[op->dst_val].transpose=p[5];
        return true;
    }
    uint64_t coord_type;
    if (!coord || op->count!=16 || p[0]!=2 ||
        !scalar_uint(v[op->ids[11]],&coord_type) || coord_type!=0x20000020) return false;
    unsigned out=op->ids[10];
    if (!mem[out].temp || !v[out] || v[out]->bit_size!=64 || v[out]->num_components!=1 ||
        glsl_get_length(mem[out].temp->type)<2) return false;
    nir_def *xy=tensor_coord(b,idx,cols,rows,threads);
    nir_def *base=nir_ushr_imm(b,nir_u2u32(b,v[out]),2);
    nir_store_array_var(b,mem[out].temp,base,nir_channel(b,xy,0),1);
    nir_store_array_var(b,mem[out].temp,nir_iadd_imm(b,base,1),nir_channel(b,xy,1),1);
    return true;
}

// Private rank-2 descriptor: base address, two extents, two element strides.
// Snapshot the arrays before the AIR lifetime.end of the caller's arguments.
static bool init_tensor(nir_builder *b,const nm_bc_inst_t *op,frame *f) {
    if (op->count!=6) return false;
    unsigned id=op->ids[0];
    nir_variable *to=f->mem[id].temp;
    nir_def *addr=f->v[op->ids[2]];
    uint64_t rank;
    if (!to || f->mem[id].stack_offset || glsl_get_length(to->type)<6 || !scalar_uint(f->v[op->ids[1]],&rank) ||
        rank!=2 || !addr || addr->bit_size!=64 || addr->num_components!=1) return false;
    nir_store_array_var(b,to,nir_imm_int(b,0),nir_unpack_64_2x32_split_x(b,addr),1);
    nir_store_array_var(b,to,nir_imm_int(b,1),nir_unpack_64_2x32_split_y(b,addr),1);
    for (unsigned j=0;j<4;j++) {
        unsigned src=op->ids[3+j/2];
        if (!f->mem[src].temp || !f->v[src] || f->v[src]->num_components!=1 ||
            glsl_get_length(f->mem[src].temp->type)<2) return false;
        nir_def *idx=nir_ushr_imm(b,nir_u2u32(b,f->v[src]),2);
        nir_def *v=nir_load_array_var(b,f->mem[src].temp,nir_iadd_imm(b,idx,j&1));
        nir_store_array_var(b,to,nir_imm_int(b,2+j),v,1);
    }
    if (glsl_get_length(to->type)>=8)
        for (unsigned j=6;j<8;j++) nir_store_array_var(b,to,nir_imm_int(b,j),nir_imm_int(b,0),1);
    return true;
}

// Store the slice displacement in elements until matmul supplies the
// element format. The optional origin and shape are consumed immediately.
static bool slice_tensor(nir_builder *b,const nm_bc_inst_t *op,frame *f) {
    uint64_t rank;
    if (op->count!=5 || !scalar_uint(f->v[op->ids[2]],&rank) || rank!=2) return false;
    storage to=f->mem[op->ids[0]], from=f->mem[op->ids[1]];
    if (!to.temp || !from.temp || to.stack_offset || from.stack_offset ||
        glsl_get_length(to.temp->type)<8 || glsl_get_length(from.temp->type)<6) return false;
    nir_def *d[8];
    for (unsigned j=0;j<8;j++)
        d[j]=j<glsl_get_length(from.temp->type) ?
            nir_load_array_var(b,from.temp,nir_imm_int(b,j)) : nir_imm_int(b,0);
    nir_def *delta=nir_pack_64_2x32_split(b,d[6],d[7]);
    for (unsigned i=3;i<=4;i++) {
        unsigned id=op->ids[i];
        storage arg=f->mem[id];
        uint64_t ptr;
        if (!arg.temp && scalar_uint(f->v[id],&ptr) && !ptr) continue;
        if (!arg.temp || arg.stack_offset || glsl_get_length(arg.temp->type)<2) return false;
        for (unsigned j=0;j<2;j++) {
            nir_def *v=nir_load_array_var(b,arg.temp,nir_imm_int(b,j));
            if (i==3) delta=nir_iadd(b,delta,nir_imul(b,nir_i2i64(b,v),nir_i2i64(b,d[4+j])));
            else d[2+j]=v;
        }
    }
    d[6]=nir_unpack_64_2x32_split_x(b,delta);
    d[7]=nir_unpack_64_2x32_split_y(b,delta);
    for (unsigned j=0;j<8;j++) nir_store_array_var(b,to.temp,nir_imm_int(b,j),d[j],1);
    return true;
}

#define RUN_COOP "__tensorops_impl_matmul2d_op_run_cooperative_"
static nir_def *tensor_load(nir_builder *b,nir_variable *var,bool slm,const char *type,
                            nir_def *x,nir_def *y) {
    nir_def *d[6];
    for (unsigned i=0;i<6;i++) d[i]=nir_load_array_var(b,var,nir_imm_int(b,i));
    nir_def *valid=nir_iand(b,nir_ult(b,x,d[2]),nir_ult(b,y,d[3]));
    unsigned bits=!strcmp(type,"f32") ? 32 : 16;
    nir_def *base=nir_pack_64_2x32_split(b,d[0],d[1]);
    nir_def *off=nir_iadd(b,nir_imul(b,nir_u2u64(b,x),nir_i2i64(b,d[4])),
                            nir_imul(b,nir_u2u64(b,y),nir_i2i64(b,d[5])));
    if (glsl_get_length(var->type)>=8)
        off=nir_iadd(b,off,nir_pack_64_2x32_split(b,nir_load_array_var(b,var,nir_imm_int(b,6)),
                                                     nir_load_array_var(b,var,nir_imm_int(b,7))));
    nir_def *addr=nir_iadd(b,base,nir_imul_imm(b,off,bits/8));
    nir_def *value=masked_access(b,addr,nir_b2i16(b,valid),NULL,slm,1,bits);
    return matrix_operand(b,value,type);
}

// The packed RHS consists of 16x16 tiles, column tile outermost. A lane
// owns two four-element runs eight rows apart. The owner and its partner
// both participate in the shuffle before selecting the appropriate run.
static nir_def *tensor_rhs(nir_builder *b,storage rhs,const char *type,nir_def *x,nir_def *y) {
    nir_def *owner=nir_ior(b,nir_ishl_imm(b,nir_iand_imm(b,y,3),1),
        nir_ior(b,nir_ishl_imm(b,nir_iand_imm(b,y,4),2),
            nir_ior(b,nir_iand_imm(b,nir_ushr_imm(b,x,2),1),nir_iand_imm(b,x,8))));
    nir_def *tile=nir_iadd(b,nir_imul_imm(b,nir_ushr_imm(b,x,4),rhs.rows/16),nir_ushr_imm(b,y,4));
    nir_def *idx=nir_iadd(b,nir_imul_imm(b,tile,8),nir_iand_imm(b,x,3));
    nir_def *parts[2];
    for (unsigned i=0;i<2;i++) {
        nir_def *j=nir_iadd_imm(b,idx,i*4);
        bool wide=!strcmp(type,"f32");
        nir_def *word=nir_load_array_var(b,rhs.temp,wide ? j : nir_ushr_imm(b,j,1));
        if (!wide) word=nir_u2u16(b,nir_ushr(b,word,nir_ishl_imm(b,nir_iand_imm(b,j,1),4)));
        parts[i]=nir_shuffle(b,word,owner);
    }
    return matrix_operand(b,nir_bcsel(b,nir_ieq_imm(b,nir_iand_imm(b,y,8),0),parts[0],parts[1]),type);
}

static bool run_tensor(nir_builder *b,const nm_bc_inst_t *op,const char *fn,frame *f) {
    bool packed=op->count==6;
    if (!packed && op->count!=7) return false;
    char left[3],right[3],type[4],other[4];
    int end=0;
    if (packed) {
        if (sscanf(fn,"%2[^_]_%3[^_]_%3[^_]_f32%n",left,type,other,&end)!=3) return false;
    } else if (sscanf(fn,"%2[^_]_%3[^_]_%2[^_]_%3[^_]_f32%n",left,type,right,other,&end)!=4 ||
               (strcmp(right,"dv") && strcmp(right,"tg"))) return false;
    if (!end || fn[end] || strcmp(type,other) || (strcmp(left,"dv") && strcmp(left,"tg")) ||
        (strcmp(type,"f32") && strcmp(type,"f16") && strcmp(type,"b16"))) return false;
    const char *format=!strcmp(type,"b16") ? "bf16" : type;
    storage a=f->mem[op->ids[1]], d=f->mem[op->ids[3]], c=f->mem[op->ids[op->count-2]];
    uint64_t threads,rank;
    if (!scalar_uint(f->v[op->ids[2]],&rank) || rank!=2 ||
        (!packed && (!scalar_uint(f->v[op->ids[4]],&rank) || rank!=2))) return false;
    if (!a.temp || !d.temp || !c.temp || !c.cols || !c.rows || !c.depth ||
        glsl_get_length(a.temp->type)<6 || (!packed && glsl_get_length(d.temp->type)<6) ||
        !scalar_uint(f->v[op->ids[op->count-1]],&threads) || (threads!=32 && threads!=64 && threads!=128) ||
        (packed && (threads!=32 || d.rows!=(c.transpose ? c.cols : c.depth) ||
                    d.cols!=(c.transpose ? c.depth : c.cols) ||
                    glsl_get_length(d.temp->type)*4<d.rows*d.cols/32*(!strcmp(type,"f32") ? 4u : 2u)))) return false;
    unsigned count=c.rows*c.cols/threads;
    if (glsl_get_length(c.temp->type)<count) return false;
    // A counted loop bounds IR size independently of the tile dimensions.
    nir_block *before=nir_cursor_current_block(b->cursor), *body=append_block(b), *done=append_block(b);
    nir_phi_instr *it=nir_phi_instr_create(b->shader);
    nir_def_init(&it->instr,&it->def,1,32);
    nir_phi_instr_add_src(it,before,nir_imm_int(b,0));
    nir_goto(b,body);
    b->cursor=nir_after_block(body);
    nir_def *idx=nir_udiv_imm(b,&it->def,c.depth), *k=nir_umod_imm(b,&it->def,c.depth);
    nir_def *xy=tensor_coord(b,idx,c.cols,c.rows,threads);
    nir_def *col=nir_channel(b,xy,0), *row=nir_channel(b,xy,1);
    nir_def *x=tensor_load(b,a.temp,!strcmp(left,"tg"),format,k,row);
    nir_def *u=c.transpose ? k : col, *v=c.transpose ? col : k;
    nir_def *y=packed ? tensor_rhs(b,d,format,u,v) :
                       tensor_load(b,d.temp,!strcmp(right,"tg"),format,u,v);
    nir_def *acc=nir_load_array_var(b,c.temp,idx);
    nir_store_array_var(b,c.temp,idx,nir_ffma(b,x,y,acc),1);
    nir_def *next=nir_iadd_imm(b,&it->def,1);
    nir_phi_instr_add_src(it,nir_cursor_current_block(b->cursor),next);
    nir_instr_insert(nir_before_block(body),&it->instr);
    nir_goto_if(b,body,nir_ult_imm(b,next,count*c.depth),done);
    b->cursor=nir_after_block(done);
    return true;
}

// Synchronously implement a subgroup copy. Each lane owns disjoint SLM
// elements. Return a non-null completed event and fence at AIR wait sites.
static nir_def *copy_tile(nir_builder *b,const nm_bc_inst_t *op,frame *f) {
    if (op->count!=12 || !f->mem[op->ids[2]].shared || f->mem[op->ids[6]].shared ||
        f->mem[op->ids[6]].temp || b->shader->info.workgroup_size[0]%32) return NULL;
    nir_def *v[12];
    for (unsigned i=0;i<12;i++) {
        v[i]=f->v[op->ids[i]];
        if (!v[i] || v[i]->num_components!=((i==5 || i==9 || i==10) ? 2 : 1) ||
            v[i]->bit_size!=(i==11 ? 32 : 64)) return NULL;
    }
    uint64_t bytes,align,clamp;
    if (!scalar_uint(v[0],&bytes) || !scalar_uint(v[1],&align) || bytes!=align ||
        (bytes!=1 && bytes!=2 && bytes!=4) || !scalar_uint(v[11],&clamp) || clamp) return NULL;
    b->shader->info.min_subgroup_size=b->shader->info.max_subgroup_size=32;
    nir_def *width=nir_channel(b,v[5],0), *total=nir_imul(b,width,nir_channel(b,v[5],1));
    nir_block *pre=nir_cursor_current_block(b->cursor), *head=append_block(b);
    nir_block *body=append_block(b), *end=append_block(b);
    nir_phi_instr *it=nir_phi_instr_create(b->shader);
    nir_def_init(&it->instr,&it->def,1,64);
    nir_phi_instr_add_src(it,pre,nir_u2u64(b,nir_load_subgroup_invocation(b)));
    nir_goto(b,head);
    b->cursor=nir_after_block(head);
    nir_goto_if(b,body,nir_ult(b,&it->def,total),end);
    b->cursor=nir_after_block(body);
    nir_def *x=nir_umod(b,&it->def,width), *y=nir_udiv(b,&it->def,width);
    nir_def *dst=nir_iadd(b,nir_imul(b,x,v[4]),nir_imul(b,y,v[3]));
    x=nir_iadd(b,x,nir_channel(b,v[10],0));
    y=nir_iadd(b,y,nir_channel(b,v[10],1));
    nir_def *valid=nir_iand(b,nir_ult(b,x,nir_channel(b,v[9],0)),nir_ult(b,y,nir_channel(b,v[9],1)));
    nir_def *src=nir_iadd(b,nir_imul(b,x,v[8]),nir_imul(b,y,v[7]));
    nir_def *addr=nir_iadd(b,v[6],nir_imul_imm(b,src,bytes));
    nir_def *value=masked_access(b,addr,nir_b2i16(b,valid),NULL,false,1,bytes*8);
    nir_store_shared(b,value,nir_u2u32(b,nir_iadd(b,v[2],nir_imul_imm(b,dst,bytes))),.align_mul=bytes);
    nir_phi_instr_add_src(it,nir_cursor_current_block(b->cursor),nir_iadd_imm(b,&it->def,32));
    nir_instr_insert(nir_before_block(head),&it->instr);
    nir_goto(b,head);
    b->cursor=nir_after_block(end);
    return nir_imm_int64(b,1);
}

static nir_def *matrix8_access(nir_builder *b,const nm_bc_inst_t *op,frame *f,bool store,unsigned bits) {
    if (op->count!=4u+store || b->shader->info.workgroup_size[0]%32 ||
        (bits!=16 && bits!=32)) return NULL;
    unsigned ptr=op->ids[store];
    nir_def *addr=f->v[ptr], *data=f->v[op->ids[0]];
    if (!addr || addr->bit_size!=64 || addr->num_components!=1 || f->mem[ptr].temp ||
        (store && (!data || data->num_components!=2 || data->bit_size!=bits))) return NULL;
    nir_def *extent=f->v[op->ids[store+1]], *stride=f->v[op->ids[store+2]], *origin=f->v[op->ids[store+3]];
    if (!extent || !stride || !origin || extent->num_components!=2 || stride->num_components!=2 ||
        origin->num_components!=2 || extent->bit_size!=64 || stride->bit_size!=64 || origin->bit_size!=64) return NULL;
    b->shader->info.min_subgroup_size=b->shader->info.max_subgroup_size=32;
    nir_def *lane=nir_load_subgroup_invocation(b);
    nir_def *row=nir_ior(b,nir_iand_imm(b,nir_ushr_imm(b,lane,1),3),
                        nir_iand_imm(b,nir_ushr_imm(b,lane,2),4));
    nir_def *col=nir_ior(b,nir_iand_imm(b,nir_ishl_imm(b,lane,1),2),
                        nir_iand_imm(b,nir_ushr_imm(b,lane,1),4));
    nir_def *pos=nir_iadd(b,origin,nir_u2u64(b,nir_vec2(b,col,row)));
    nir_def *out[2];
    for (unsigned j=0;j<2;j++) {
        nir_def *xy=j ? nir_iadd(b,pos,nir_vec2(b,nir_imm_int64(b,1),nir_imm_int64(b,0))) : pos;
        nir_def *ok=nir_ult(b,xy,extent);
        nir_def *mask=nir_b2i16(b,nir_iand(b,nir_channel(b,ok,0),nir_channel(b,ok,1)));
        nir_def *off=nir_imul(b,xy,stride);
        nir_def *index=nir_iadd(b,nir_channel(b,off,0),nir_channel(b,off,1));
        out[j]=masked_access(b,nir_iadd(b,addr,nir_imul_imm(b,index,bits/8)),mask,
                             store ? nir_channel(b,data,j) : NULL,f->mem[ptr].shared,1,bits);
    }
    return store ? nir_imm_true(b) : nir_vec2(b,out[0],out[1]);
}
