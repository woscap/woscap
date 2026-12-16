#include "dwt_common.h"
uint local_index;
layout(std430, binding=0) readonly buffer Pixels { uint src[]; };
layout(std430, binding=1) buffer Low { uint ll[]; };
layout(std430, binding=2) writeonly buffer Quant { uint dst[]; };
layout(push_constant) uniform Params {
    int w, h, level, srcBase, llBase, dstBase;
    float inv, hhInv, dcInv;
#ifdef RAW_INPUT
    ivec2 tileOffset;
#endif
} p;

#ifdef RAW_INPUT
const bool rawInput = true;
const bool finalLevel = false;
ivec2 tile_id() { return ivec2(gl_WorkGroupID.xy) + p.tileOffset; }
#else
bool rawInput = p.level == 0;
bool finalLevel = p.level == 3;
ivec2 tile_id() { return ivec2(gl_WorkGroupID.xy); }
#endif

// Whole-sample symmetric extension. Outermost unused lanes are clamped.
int mirror(int x,int n) { return clamp(min(abs(x),2*n-2-abs(x)),0,n-1); }
FLOAT sample_at(int x,int y) {
    int i = p.srcBase + mirror(y,p.h)*p.w + mirror(x,p.w);
    if (rawInput)
        return FLOAT(int(bitfieldExtract(src[i/4],8*(i%4),8))-128);
    return FLOAT(unpackHalf2x16(ll[i/2])[i&1]);
}
VEC4 load4(int x, int y) {
#ifdef INTERIOR_TILE
    int offset=p.srcBase+y*p.w+x;
#else
    int offset=p.srcBase+mirror(y,p.h)*p.w+x;
    if (x<0 || x+3>=p.w)
        return VEC4(sample_at(x,y),sample_at(x+1,y),sample_at(x+2,y),sample_at(x+3,y));
#endif
    if (rawInput) {
        uint u=src[offset/4];
        return VEC4(ivec4(u&255u,(u>>8)&255u,(u>>16)&255u,u>>24)-128);
    }
    return VEC4(unpackHalf2x16(ll[offset/2]),unpackHalf2x16(ll[offset/2+1]));
}
void load_image_with_apron() {
    ivec2 base=tile_id()*32-4;
    for (int i=int(local_index);i<200;i+=64) {
        int x=(i%10)*4,y=i/10;
        VEC4 a=load4(base.x+x,base.y+2*y);
        VEC4 b=load4(base.x+x,base.y+2*y+1);
        store_shared(y,x,VEC2(a.x,b.x));
        store_shared(y,x+1,VEC2(a.y,b.y));
        store_shared(y,x+2,VEC2(a.z,b.z));
        store_shared(y,x+3,VEC2(a.w,b.w));
    }
}
