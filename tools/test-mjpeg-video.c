// -*- coding: utf-8 -*-
#include <assert.h>
#include "avi_mjpeg.h"
int main(int argc,char **argv)
{
    FILE *bad=tmpfile(); assert(bad);
    fwrite("RIFF\377\377\377\377AVI ",1,12,bad);
    avi_mjpeg_t v; assert(!avi_mjpeg_open(bad,&v)); fclose(bad);
    for(int i=1;i<argc;++i) {
        FILE *f=fopen(argv[i],"rb"); assert(f);
        assert(avi_mjpeg_open(f,&v));
        assert(v.count>=300 && v.rate==30*v.scale);
        unsigned w,h; const char *name=strstr(argv[i],"testsrc2_");
        if(name) { assert(v.count==300 && sscanf(name,"testsrc2_%ux%u",&w,&h)==2); }
        else if((name=strstr(argv[i],"ysjf_"))) { assert(sscanf(name,"ysjf_%ux%u",&w,&h)==2); }
        else { name=strstr(argv[i],"anime_"); assert(name && sscanf(name,"anime_%ux%u",&w,&h)==2); }
        assert(v.width==w && v.height==h);
        for(unsigned n=0;n<v.count;++n) {
            unsigned char marker[2]; avi_frame_t frame=v.frames[n];
            assert(!fseek(f,frame.offset,SEEK_SET) && fread(marker,1,2,f)==2 && marker[0]==255 && marker[1]==216);
            assert(!fseek(f,frame.offset+frame.bytes-2,SEEK_SET) && fread(marker,1,2,f)==2 && marker[0]==255 && marker[1]==217);
        }
        printf("通过：%ux%u，%u 帧 AVI 索引与 JPEG 边界\n",w,h,v.count);
        free(v.frames); fclose(f);
    }
    return 0;
}
