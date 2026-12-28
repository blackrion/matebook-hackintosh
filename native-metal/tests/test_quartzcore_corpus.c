// SPDX-License-Identifier: MIT
#include "../air/direct.h"
#include "../compiler/air_render.h"
#include "../compiler/air_to_intel.h"
#include "image_audit.h"
#include <errno.h>
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/mman.h>
#include <sys/stat.h>
#ifdef NDEBUG
#error QuartzCore requires Mesa validation
#endif

typedef struct { unsigned count, air, nir, isa; } stats;
typedef struct { char reason[256]; unsigned count; } failure;

static int ranked(const void *a, const void *b) {
    const failure *x = a, *y = b;
    return x->count == y->count ? strcmp(x->reason,y->reason) : x->count < y->count ? 1 : -1;
}

static void record(failure *list, unsigned *count, const char *err) {
    char key[256];
    unsigned block, code, inst, subop;
    if (sscanf(err,"block=%u record=%u",&block,&code) == 2) {
        const char *op = "";
        if (block == 12) {
            switch (code) {
            case 8: op = " SHUFFLEVECTOR"; break;
            case 12: op = " SWITCH"; break;
            case 19: op = " ALLOCA"; break;
            case 29: op = " VSELECT"; break;
            case 34: op = " CALL"; break;
            }
        }
        snprintf(key,sizeof(key),"block=%u record=%u%s",block,code,op);
    } else if (sscanf(err,"#%u CALL subop=%u",&inst,&subop) == 2 && strrchr(err,' '))
        snprintf(key,sizeof(key),"CALL %.240s",strrchr(err,' ')+1);
    else if (sscanf(err,"#%u",&inst) == 1 && strchr(err,' '))
        snprintf(key,sizeof(key),"%s",strchr(err,' ')+1);
    else snprintf(key,sizeof(key),"%s",err);
    unsigned i = 0;
    while (i < *count && strcmp(list[i].reason,key)) i++;
    if (i == *count) {
        strcpy(list[i].reason,key);
        (*count)++;
    }
    list[i].count++;
}

static const char *label[] = {"VS","FS","CS","total","imageblock","library"};

static nm_air_module_t visible[2];
static unsigned linked, linked_isa, exports, decoded_exports, unlinked, freezes;

// Isolate both decoding and compilation. Each phase has a wall-clock
// budget. Only a fully returned binary is counted. Preserve export order.
enum { MPS_WORKERS = 10, MPS_TIMEOUT = 2, RETRY_TIMEOUT = 18 };
static unsigned ordinal;
static bool retry_entry(unsigned index) {
    const char *list=getenv("NM_MPS_RETRY");
    if (!list) return false;
    char token[32];
    snprintf(token,sizeof(token),",%u,",index);
    return strstr(list,token)!=NULL;
}
static void timed_out(int sig) {
    (void)sig;
    _exit(124);
}
typedef struct {
    const char *name;
    bool tile, air, valid;
    unsigned bytes, index;
    char error[768];
} kernel_result;

typedef struct { pid_t pid; int fd; kernel_result *result; } job;

static bool collect(job jobs[MPS_WORKERS], unsigned *active) {
    int status;
    pid_t pid = waitpid(-1,&status,0);
    unsigned i = 0;
    while (i < *active && jobs[i].pid != pid) i++;
    if (pid < 0 || i == *active) return false;
    job done = jobs[i];
    jobs[i] = jobs[--*active];
    kernel_result *result = done.result;
    bool decoded = false;
    ssize_t header = read(done.fd,&decoded,sizeof(decoded));
    kernel_result reply;
    ssize_t bytes = read(done.fd,&reply,sizeof(reply));
    close(done.fd);
    if (WIFEXITED(status) && WEXITSTATUS(status) == 124) {
        result->air = header == sizeof(decoded) && decoded;
        unsigned seconds=result->air && getenv("NM_MPS_RETRY") ? RETRY_TIMEOUT : MPS_TIMEOUT;
        snprintf(result->error,sizeof(result->error),"timeout %s %us",
                 result->air ? "compile" : "decode",seconds);
        return true;
    }
    if (WIFSIGNALED(status)) {
        snprintf(result->error,sizeof(result->error),"compiler signal %d",WTERMSIG(status));
        return true;
    }
    if (status || header != sizeof(decoded) || bytes != sizeof(reply)) return false;
    *result = reply;
    return true;
}

static int scan(const char *path, stats totals[6], failure **failures, unsigned *count) {
    FILE *fp = fopen(path,"rb");
    struct stat st;
    if (!fp) return 1;
    if (fstat(fileno(fp),&st) || st.st_size <= 0) {
        fclose(fp);
        return 1;
    }
    uint8_t *data = mmap(NULL,st.st_size,PROT_READ,MAP_PRIVATE,fileno(fp),0);
    fclose(fp);
    if (data == MAP_FAILED) return 1;

    int status = 1;
    unsigned modules = 0, active = 0, kernels = 0;
    job jobs[MPS_WORKERS];
    kernel_result *results = NULL;
    nm_metallib_t lib = {0};
    nm_air_module_t m = {0};
    if (!direct(data,st.st_size,&lib)) goto done;
    size_t capacity = *count + lib.function_count;
    failure *list = realloc(*failures,capacity*sizeof(*list));
    if (!list) goto done;
    memset(list+*count,0,lib.function_count*sizeof(*list));
    *failures = list;
    if (getenv("NM_MPS")) {
        results = calloc(lib.function_count,sizeof(*results));
        if (!results) goto done;
    }
    bool retry=results && getenv("NM_MPS_RETRY");
    for (size_t i = 0; i < lib.function_count; i++) {
        nm_metallib_fn_t *f = &lib.functions[i];
        // Several exported names may share the same bitcode slice.
        bool alias = false;
        for (size_t j=0; j<i; j++)
            if (lib.functions[j].bitcode == f->bitcode) alias = true;
        if (alias && f->stage <= NM_AIR_STAGE_KERNEL) continue;
        if (retry && f->stage!=NM_AIR_STAGE_KERNEL) continue;
        if (!alias) modules++;
        bool library = f->stage > NM_AIR_STAGE_KERNEL;
        bool tile = !library && memmem(f->bitcode,f->bitcode_size,"imageblock",10) != NULL;
        if (!results || f->stage != NM_AIR_STAGE_KERNEL)
            printf("%s %s%s ",label[library ? 5 : f->stage],f->name,tile ? " [imageblock]" : "");
        fflush(stdout);
        char err[768];
        if (results && f->stage == NM_AIR_STAGE_KERNEL) {
            // One-based ordinal across all libraries, including duplicate names.
            ordinal++;
            if (retry && !retry_entry(ordinal)) continue;
            kernel_result *result = &results[kernels++];
            result->index = ordinal;
            result->name = f->name;
            result->tile = tile;
            if (active == (retry ? 1u : MPS_WORKERS) && !collect(jobs,&active)) goto done;
            int fd[2];
            if (pipe(fd)) goto done;
            pid_t pid = fork();
            if (pid < 0) {
                close(fd[0]);
                close(fd[1]);
                goto done;
            }
            if (!pid) {
                close(fd[0]);
                if (signal(SIGALRM,timed_out) == SIG_ERR) _exit(1);
                alarm(MPS_TIMEOUT);
                result->air = nm_air_bc_decode(f->bitcode,f->bitcode_size,f->name,&m,
                                               result->error,sizeof(result->error));
                alarm(0);
                if (write(fd[1],&result->air,sizeof(result->air)) != sizeof(result->air)) _exit(1);
                if (result->air) {
                    if (m.stage != f->stage) _exit(1);
                    m.strided_callbacks = true;
                    nm_intel_cs_binary_t cs;
                    alarm(retry ? RETRY_TIMEOUT : MPS_TIMEOUT);
                    if (nm_compile_air_to_intel_cs(&m,32,&cs,result->error,sizeof(result->error)))
                        result->bytes = cs.binary_size;
                    alarm(0);
                    result->valid = cs.validated;
                    nm_intel_cs_binary_dispose(&cs);
                }
                _exit(write(fd[1],result,sizeof(*result)) == sizeof(*result) ? 0 : 1);
            }
            close(fd[1]);
            jobs[active++] = (job){pid,fd[0],result};
            continue;
        }
        // The three QuartzCore fixed fragments produce ~1.6 MiB each.
        bool large = f->stage == NM_AIR_STAGE_FRAGMENT && !strncmp(f->name,"fixed_frag_",11);
        alarm(large ? 300 : 15);
        bool ok = nm_air_bc_decode(f->bitcode,f->bitcode_size,f->name,&m,err,sizeof(err));
        if (ok && (library ? m.stage != NM_AIR_STAGE_UNKNOWN : m.stage != f->stage)) goto done;
        if (library) {
            if (!exports) {
                nm_air_module_t absent;
                char why[128];
                if (nm_air_bc_decode(f->bitcode,f->bitcode_size,"__missing_export__",&absent,why,sizeof(why))) {
                    nm_air_module_dispose(&absent);
                    goto done;
                }
            }
            exports++;
            decoded_exports += ok;
            printf("visible AIR=%d %s\n",ok,err);
            nm_air_module_dispose(&m);
            if (!alias) {
                totals[5].count++;
                totals[3].count++;
                totals[5].air += ok;
                totals[3].air += ok;
            }
            if (!ok && !results) record(list,count,err);
            alarm(0);
            continue;
        }

        bool valid = false;
        unsigned bytes = 0;
        if (ok && f->stage == NM_AIR_STAGE_KERNEL) {
            if (tile) for (unsigned j=0; j<m.inst_count; j++)
                if (m.insts[j].kind == NM_OP_FREEZE) { freezes++; break; }
            for (unsigned j=0; j<m.arg_count; j++)
                if (m.args[j].kind == NM_ARG_FUNCTION_TABLE && visible[0].inst_count) {
                    if (!linked) {
                        // An incompatible signature must not be silently substituted.
                        nm_air_module_t bad = visible[0];
                        bad.kernel_fn_type_id = bad.types[bad.kernel_fn_type_id].elem_type;
                        m.visible = &bad;
                        nm_intel_cs_binary_t rejected;
                        bool accepted = nm_compile_air_to_intel_cs(&m,32,&rejected,err,sizeof(err));
                        nm_intel_cs_binary_dispose(&rejected);
                        if (accepted || !strstr(err,"visible signature mismatch")) goto done;
                    }
                    m.visible = visible;
                    m.visible_count = visible[1].inst_count ? 2 : 0;
                    linked++;
                    printf("[linked %s] ",visible[0].kernel_name);
                    break;
                }
            nm_intel_cs_binary_t cs;
            if (nm_compile_air_to_intel_cs(&m,32,&cs,err,sizeof(err))) bytes = cs.binary_size;
            valid = cs.validated;
            nm_intel_cs_binary_dispose(&cs);
            if (m.visible && bytes) linked_isa++;
            if (!bytes && !strcmp(err,"unlinked visible function table")) unlinked++;
        } else if (ok) bytes = nm_compile_stage(&m,&valid,err,sizeof(err));
        printf("AIR=%d NIR=%d ISA=%uB %s\n",ok,valid,bytes,err);
        if (bytes && !valid) goto done;
        if (!bytes && (!tile || getenv("NM_MPS")))
            record(list,count,err);
        for (unsigned j = 0; j < 6; j++) {
            if (j != (library ? 5u : (unsigned)f->stage) && j != 3 && !(tile && j == 4)) continue;
            totals[j].count++;
            totals[j].air += ok;
            totals[j].nir += valid;
            totals[j].isa += bytes != 0;
        }
        nm_air_module_dispose(&m);
        alarm(0);
    }
    while (active) if (!collect(jobs,&active)) goto done;
    for (unsigned i=0; i<kernels; i++) {
        kernel_result *r = results+i;
        if (retry) printf("retry ordinal %u\n",r->index);
        printf("CS %s%s AIR=%d NIR=%d ISA=%uB %s\n",r->name,r->tile ? " [imageblock]" : "",
               r->air,r->valid,r->bytes,r->error);
        if (r->bytes && !r->valid) goto done;
        if (!r->bytes) record(list,count,r->error);
        for (unsigned j=2; j <= (r->tile ? 4u : 3u); j++) {
            totals[j].count++;
            totals[j].air += r->air;
            totals[j].nir += r->valid;
            totals[j].isa += r->bytes != 0;
        }
    }
    printf("%s exports=%zu modules=%u\n",path,lib.function_count,modules);
    status = 0;
done:
    alarm(0);
    while (active) {
        job pending = jobs[--active];
        close(pending.fd);
        while (waitpid(pending.pid,NULL,0) < 0 && errno == EINTR) {}
    }
    nm_air_module_dispose(&m);
    free(results);
    nm_metallib_dispose(&lib);
    munmap(data,st.st_size);
    return status;
}

int main(int argc, char **argv) {
    const char *fixture = getenv("NM_VISIBLE_METALLIB");
    if (fixture) {
        uint8_t data[65536];
        FILE *fp = fopen(fixture,"rb");
        if (!fp) return 1;
        size_t size = fread(data,1,sizeof(data),fp);
        fclose(fp);
        nm_metallib_t lib = {0};
        char err[256];
        if (!direct(data,size,&lib)) return 1;
        const nm_metallib_fn_t *f = nm_metallib_find(&lib,"apply_gain");
        if (!f || !nm_air_bc_decode(f->bitcode,f->bitcode_size,f->name,visible,err,sizeof(err)) ||
            visible[0].stage != NM_AIR_STAGE_UNKNOWN) return 1;
        if (getenv("NM_DYNAMIC")) {
            f = nm_metallib_find(&lib,"add_bias");
            if (!f || !nm_air_bc_decode(f->bitcode,f->bitcode_size,f->name,visible+1,err,sizeof(err)) ||
                visible[1].stage != NM_AIR_STAGE_UNKNOWN) return 1;
        }
        nm_metallib_dispose(&lib);
    }
    stats totals[6] = {0};
    failure *failures = NULL;
    unsigned count = 0;
    const char *quartz = "/System/Library/Frameworks/QuartzCore.framework/Resources/default.metallib";
    int npaths = argc == 1 ? 1 : argc - 1;
    for (int i = 0; i < npaths; i++) {
        if (scan(argc == 1 ? quartz : argv[i+1],totals,&failures,&count)) {
            free(failures);
            nm_air_module_dispose(visible);
            nm_air_module_dispose(visible+1);
            return 1;
        }
    }
    if (count) qsort(failures,count,sizeof(*failures),ranked);
    for (unsigned i=0; i<count && i<5; i++)
        printf("%s %u %s\n",getenv("NM_MPS") ? "MPS" : "non-imageblock",failures[i].count,failures[i].reason);
    free(failures);
    for (unsigned j=0; j<6; j++) {
        stats t = totals[j];
        if (t.count) printf("%s AIR=%u/%u NIR=%u/%u ISA=%u/%u\n",label[j],t.air,t.count,t.nir,t.count,t.isa,t.count);
    }
    nm_air_module_dispose(visible);
    nm_air_module_dispose(visible+1);
    if (exports) printf("library exports AIR=%u/%u (no independent stage)\n",decoded_exports,exports);
    if (linked) printf("%s visible linkage ISA=%u/%u\n",getenv("NM_DYNAMIC") ? "dynamic" : "monomorphic",linked_isa,linked);
    if (!audit_passed(audit_loaded_images())) return 1;
    if (getenv("NM_MPS") && getenv("NM_MPS_RETRY"))
        return !totals[2].count || totals[2].isa != totals[2].count;
    if (fixture || getenv("NM_CHECK_UNLINKED")) {
        if (totals[2].count != 360 || totals[2].air != 360 || totals[5].count != 1822 ||
            exports != 2887 || decoded_exports != exports) return 1;
        if (!fixture) return totals[2].isa != 60 || unlinked != 300;
        return totals[2].isa != 360 || linked != 300 || linked_isa != 300;
    }
    if (argc == 2 && strstr(argv[1],"/CoreUI.framework/"))
        return exports != 17 || decoded_exports != 17 || totals[5].count != 1;
    if (argc > 1) return !totals[3].count;
    return !(totals[0].count == 37 && totals[1].count == 119 && totals[2].count == 24 &&
             totals[4].count == 16 && totals[0].isa == 37 && totals[1].isa == 119 &&
             freezes >= 10 && totals[2].isa == 24 && totals[4].isa == 16 && totals[3].isa == 180);
}
