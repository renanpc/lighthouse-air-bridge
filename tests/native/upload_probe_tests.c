#include <assert.h>
#include <stdio.h>
#include "../../headset/airlink-agent/airlink_upload_probe.c"

static int original_calls;
static unsigned char input[208],object[256],header_buffer[32];
static void original_fixture(void *self,const void *state,void *header,int64_t offset,bool flag,int kind) {
    assert(self==object && state==input && header==header_buffer);
    assert(offset==123456 && flag && kind==7);
    ++original_calls;
    memset((unsigned char *)self+0x30,0x45,6);
}

int main(void) {
    upload_original=original_fixture;
    memset(input,0xa5,sizeof(input));
    unsigned char before[208];memcpy(before,input,sizeof(input));
    probe_until_ns=0;
    observe_upload(object,input,header_buffer,123456,true,7);
    assert(original_calls==1 && !memcmp(before,input,sizeof(input)));
    for (int i=0;i<6;++i) assert(object[0x30+i]==0x45);
    probe_until_ns=probe_now()+1000000000ull;
    observe_upload(object,input,header_buffer,123456,true,7);
    assert(original_calls==2 && !memcmp(before,input,sizeof(input)));
    puts("PASS upload tap forwards exact pointers/scalars, calls original once, preserves input and constructor output");
    return 0;
}
