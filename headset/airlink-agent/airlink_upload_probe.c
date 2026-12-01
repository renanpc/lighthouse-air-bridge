#define _GNU_SOURCE
#include <android/log.h>
#include <jni.h>
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

/* Firmware-specific read-only tap. AArch64 passes the 208-byte by-value
   sxrControllerState indirectly in x1; retaining that pointer forwards the
   caller's exact object without interpreting/copying its C++ type. The verified
   constructor uses x0=this, x1=state, x2=header, x3=offset, w4=bool, w5=int.
   It consumes position at 0x10 and stores encoded XYZ at this+0x30. */
typedef void (*UploadCtor)(void *, const void *, void *, int64_t, bool, int);
static UploadCtor upload_original;
static uintptr_t upload_base;
static uint64_t probe_until_ns, probe_last_ns[2];
static unsigned probe_calls[2];
static int probe_started;

static uint64_t probe_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_BOOTTIME,&t);
    return (uint64_t)t.tv_sec*1000000000ull+t.tv_nsec;
}

static void observe_upload(void *self, const void *state, void *header,
                           int64_t offset, bool flag, int kind) {
    uintptr_t caller=(uintptr_t)__builtin_return_address(0)-upload_base;
    upload_original(self,state,header,offset,flag,kind);
    uint64_t now=probe_now();
    if (now>=__atomic_load_n(&probe_until_ns,__ATOMIC_ACQUIRE)) return;
    int hand=caller==0x2de714 ? 0 : caller==0x2de870 ? 1 : -1;
    if (hand<0) return;
    unsigned calls=__atomic_add_fetch(&probe_calls[hand],1,__ATOMIC_RELAXED);
    uint64_t previous=__atomic_load_n(&probe_last_ns[hand],__ATOMIC_RELAXED);
    if (now-previous<1000000000ull ||
        !__atomic_compare_exchange_n(&probe_last_ns[hand],&previous,now,0,
                                     __ATOMIC_RELAXED,__ATOMIC_RELAXED)) return;
    float position[3],velocity[3];
    uint64_t timestamp;
    uint16_t encoded[3];
    memcpy(position,(const uint8_t *)state+0x10,sizeof(position));
    memcpy(velocity,(const uint8_t *)state+0x90,sizeof(velocity));
    memcpy(&timestamp,(const uint8_t *)state+0x38,sizeof(timestamp));
    memcpy(encoded,(const uint8_t *)self+0x30,sizeof(encoded));
    __android_log_print(ANDROID_LOG_INFO,"PimaxLHUpload",
        "upload hand=%d calls=%u p=(%.4f,%.4f,%.4f) v=(%.4f,%.4f,%.4f) timestamp=%llu encoded=(%04x,%04x,%04x) flag=%d kind=%d",
        hand+1,calls,position[0],position[1],position[2],velocity[0],velocity[1],velocity[2],
        (unsigned long long)timestamp,encoded[0],encoded[1],encoded[2],flag,kind);
}

typedef struct { void **slot; uintptr_t base; } UploadSlot;
static int find_upload_slot(struct dl_phdr_info *info,size_t size,void *opaque) {
    (void)size;
    UploadSlot *result=opaque;
    const char *suffix="/libvrstreaming.so";
    size_t len=strlen(info->dlpi_name),tail=strlen(suffix);
    if (len<tail || strcmp(info->dlpi_name+len-tail,suffix)) return 0;
    uintptr_t base=info->dlpi_addr;
    ElfW(Dyn) *dynamic=NULL;
    for (int i=0;i<info->dlpi_phnum;++i)
        if (info->dlpi_phdr[i].p_type==PT_DYNAMIC)
            dynamic=(ElfW(Dyn) *)(base+info->dlpi_phdr[i].p_vaddr);
    if (!dynamic) return 0;
    ElfW(Sym) *symbols=NULL;
    const char *strings=NULL;
    ElfW(Rela) *relocations=NULL;
    size_t bytes=0;
    for (ElfW(Dyn) *d=dynamic;d->d_tag!=DT_NULL;++d) {
        uintptr_t ptr=d->d_un.d_ptr;
        ptr=ptr>=base?ptr:base+ptr;
        if (d->d_tag==DT_SYMTAB) symbols=(ElfW(Sym) *)ptr;
        if (d->d_tag==DT_STRTAB) strings=(const char *)ptr;
        if (d->d_tag==DT_JMPREL) relocations=(ElfW(Rela) *)ptr;
        if (d->d_tag==DT_PLTRELSZ) bytes=d->d_un.d_val;
    }
    if (!symbols || !strings || !relocations) return 0;
    for (size_t i=0;i<bytes/sizeof(*relocations);++i) {
        const char *name=strings+symbols[ELF64_R_SYM(relocations[i].r_info)].st_name;
        if (!strcmp(name,"_ZN16UploadControlDofC1E18sxrControllerStateR9PkgHeaderlbi")) {
            result->slot=(void **)(base+relocations[i].r_offset);
            result->base=base;
            return 1;
        }
    }
    return 0;
}

JNIEXPORT jint JNICALL Agent_OnAttach(JavaVM *vm,char *options,void *reserved) {
    (void)vm;(void)options;(void)reserved;
    /* Reattaching the same already loaded probe only rearms bounded logging. */
    int expected=0;
    if (__atomic_compare_exchange_n(&probe_started,&expected,1,0,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST)) {
        void *module=dlopen("libvrstreaming.so",RTLD_NOW|RTLD_NOLOAD);
        if (!module) goto failed;
        upload_original=(UploadCtor)dlsym(module,"_ZN16UploadControlDofC1E18sxrControllerStateR9PkgHeaderlbi");
        UploadSlot found={0};
        dl_iterate_phdr(find_upload_slot,&found);
        if (!upload_original || !found.slot ||
            __atomic_load_n(found.slot,__ATOMIC_SEQ_CST)!=(void *)upload_original) goto failed;
        upload_base=found.base;
        long page_size=sysconf(_SC_PAGESIZE);
        uintptr_t page=(uintptr_t)found.slot & ~((uintptr_t)page_size-1);
        if (mprotect((void *)page,page_size,PROT_READ|PROT_WRITE)) goto failed;
        __atomic_store_n(found.slot,(void *)observe_upload,__ATOMIC_SEQ_CST);
        mprotect((void *)page,page_size,PROT_READ);
        __atomic_store_n(&probe_started,2,__ATOMIC_SEQ_CST);
    } else if (expected!=2) return JNI_ERR;
    __atomic_store_n(&probe_until_ns,probe_now()+60000000000ull,__ATOMIC_RELEASE);
    __android_log_print(ANDROID_LOG_WARN,"PimaxLHUpload","read-only upload probe armed for 60 seconds");
    return JNI_OK;
failed:
    __atomic_store_n(&probe_started,0,__ATOMIC_SEQ_CST);
    return JNI_ERR;
}
