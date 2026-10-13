// -*- coding: utf-8 -*-
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

typedef struct { uint32_t offset, bytes; } avi_frame_t;
typedef struct {
    uint32_t width, height, rate, scale, count, capacity, largest;
    avi_frame_t *frames;
    bool video;
} avi_mjpeg_t;

static inline uint32_t avi_u32(const uint8_t *p)
{ return (uint32_t)p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24); }

// 只接受单视频流的普通 RIFF AVI；所有块长度、递归层数和帧索引均设上限。
static bool avi_chunks(FILE *f, uint32_t begin, uint32_t end, unsigned depth, bool movi, avi_mjpeg_t *v)
{
    if (depth > 8) return false;
    for (uint32_t pos=begin; pos<end; ) {
        uint8_t h[64];
        if (end-pos<8 || fseek(f,pos,SEEK_SET) || fread(h,1,8,f)!=8) return false;
        uint32_t size=avi_u32(h+4), data=pos+8;
        if (size>end-data) return false;
        if (!memcmp(h,"LIST",4)) {
            if (size<4 || fread(h+8,1,4,f)!=4) return false;
            bool pictures=movi || !memcmp(h+8,"movi",4);
            if (!avi_chunks(f,data+4,data+size,depth+1,pictures,v)) return false;
        } else if (!movi && !memcmp(h,"strh",4)) {
            if (size<56 || fread(h+8,1,56,f)!=56 || memcmp(h+8,"vids",4) ||
                (memcmp(h+12,"MJPG",4) && memcmp(h+12,"mjpg",4)) || v->video) return false;
            v->video=true;
            v->scale=avi_u32(h+28); v->rate=avi_u32(h+32);
            v->capacity=avi_u32(h+40);
            if (!v->scale || !v->rate || !v->capacity || v->capacity>120000) return false;
            if (v->scale>1000000 || v->rate>1000000 || v->rate<v->scale ||
                (uint64_t)v->rate>240ULL*v->scale ||
                (uint64_t)v->capacity*v->scale>3600ULL*v->rate) return false;
            v->frames=calloc(v->capacity,sizeof(*v->frames));
            if (!v->frames) return false;
        } else if (!movi && !memcmp(h,"strf",4)) {
            if (!v->video || size<40 || fread(h+8,1,40,f)!=40 || memcmp(h+24,"MJPG",4)) return false;
            v->width=avi_u32(h+12); v->height=avi_u32(h+16);
            if (!v->width || !v->height || v->width>8192 || v->height>8192) return false;
        } else if (movi && (!memcmp(h,"00dc",4) || !memcmp(h,"00db",4))) {
            if (!v->frames || v->count>=v->capacity || !size || size>2*1024*1024) return false;
            v->frames[v->count++]=(avi_frame_t){data,size};
            if (size>v->largest) v->largest=size;
        } else if (movi && h[2]=='d' && (h[3]=='c' || h[3]=='b')) return false;
        uint64_t next=(uint64_t)data+size+(size&1);
        if (next>end) return false;
        pos=(uint32_t)next;
    }
    return true;
}

static bool avi_mjpeg_open(FILE *f, avi_mjpeg_t *v)
{
    uint8_t h[12];
    memset(v,0,sizeof(*v));
    if (fseek(f,0,SEEK_END)) return false;
    long length=ftell(f);
    if (length<12 || length>512*1024*1024 || fseek(f,0,SEEK_SET) || fread(h,1,12,f)!=12 ||
        memcmp(h,"RIFF",4) || memcmp(h+8,"AVI ",4)) return false;
    uint64_t end=(uint64_t)avi_u32(h+4)+8;
    if (end!=(uint64_t)length || !avi_chunks(f,12,(uint32_t)end,0,false,v) ||
        !v->video || !v->width || !v->height || v->count!=v->capacity) {
        free(v->frames); memset(v,0,sizeof(*v)); return false;
    }
    return true;
}
