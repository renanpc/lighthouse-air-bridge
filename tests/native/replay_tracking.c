#include <stdio.h>
#include "../../headset/airlink-agent/tracking_math.h"

int main(void) {
    TrackingFilter filters[4]={0};
    unsigned source;
    unsigned long long ticks,ns;
    TrackingPose raw;
    while (scanf("%u %llu %llu %lf %lf %lf %lf %lf %lf %lf", &source,&ticks,&ns,
        &raw.p[0],&raw.p[1],&raw.p[2],&raw.q[0],&raw.q[1],&raw.q[2],&raw.q[3])==10) {
        if (source<1 || source>3) return 2;
        raw.ticks=ticks;raw.published_ns=ns;raw.valid=0;
        memset(raw.velocity,0,sizeof(raw.velocity));
        memset(raw.gyro,0,sizeof(raw.gyro));
        /* Best-case transport replay: publication is immediately received.
           Uses the production filter, but never attaches to Airlink. */
        if (!tm_update(&filters[source],raw,ns)) continue;
        TrackingPose *p=&filters[source].pose;
        printf("POSE %u %llu %llu %.17g %.17g %.17g %.17g %.17g %.17g %.17g\n",
            source,ticks,ns,p->p[0],p->p[1],p->p[2],p->q[0],p->q[1],p->q[2],p->q[3]);
    }
    for (unsigned s=1;s<=3;++s) {
        TrackingFilter *f=&filters[s];
        printf("STAT %u %llu %llu %llu %llu %llu\n",s,
            (unsigned long long)f->accepted,(unsigned long long)f->invalid,
            (unsigned long long)f->reordered,(unsigned long long)f->outliers,
            (unsigned long long)f->reacquired);
    }
    return 0;
}
