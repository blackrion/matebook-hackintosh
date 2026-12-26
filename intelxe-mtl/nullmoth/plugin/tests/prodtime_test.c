#include "../nvmtl_prodtime.h"
#include <assert.h>

int main(void) {
    pt_batch b = {0};
    pt_sample s = {.start=1000,.parts=2,.surface=1,.capture=1};
    pt_part(&s,1,1000,4000,8000,9000);
    pt_part(&s,0,1000,7000,12000,13000);
    assert(s.ns[PT_QUEUE]==2000 && s.ns[PT_PREP]==1000);
    assert(s.ns[PT_FENCE]==7000 && s.ns[PT_MARK]==2000);
    assert(s.ns[PT_FIRST]==3000 && s.ns[PT_LAST]==6000);
    for (unsigned i=0;i<PT_KINDS;i++) pt_copy_add(&s,i,1,4096*(i+1));
    pt_add(&b,s,15000);
    assert(b.surface==1 && b.capture==1 && b.multi==1 && b.parts==2 && b.max_parts==2);
    assert(!b.n[PT_GPU] && !b.n[PT_LAG] && b.sum[PT_CAPTURE]==14000);
    assert(b.sum[PT_FINISH]==2000 && pt_unknown(&b)==0);
    for (unsigned i=0;i<PT_KINDS;i++) assert(b.copies[i].count==1 && b.copies[i].bytes==4096*(i+1));
    pt_json(stdout,&b);
    memset(&b,0,sizeof b);
    for (unsigned i=PT_WINDOW;i>0;i--) {
        pt_sample one = {.start=1,.parts=1};
        pt_part(&one,0,0,1,1+i*1000,1+i*1000);
        pt_add(&b,one,1+i*1000);
    }
    pt_add(&b,s,15000);
    assert(b.count==PT_WINDOW && pt_unknown(&b)<5.0);
    pt_json(stdout,&b);
    assert(pt_rank(b.ns[PT_FENCE],b.count,50)==120);
    assert(pt_rank(b.ns[PT_FENCE],b.count,95)==228);
    assert(pt_rank(b.ns[PT_FENCE],b.count,99)==238);
    memset(&b,0,sizeof b);
    pt_add(&b,(pt_sample){.start=1},1001);
    assert(pt_unknown(&b)==100 && !b.n[PT_FIRST]);
    memset(&b,0,sizeof b);
    pt_sample sk = {.start=100,.parts=1};
    pt_skip_part(&sk,30,400);
    pt_add(&b,sk,500);
    assert(b.skipped==1 && b.sum[PT_PREP]==30 && b.sum[PT_QUEUE]==270 && b.sum[PT_FINISH]==100 && pt_unknown(&b)==0);
    return 0;
}
