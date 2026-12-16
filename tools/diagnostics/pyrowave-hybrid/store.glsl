    // Four consecutive coefficients per band and lane, signed bytes.
    int x=int(local_index%4)*4, y=int(local_index/4);
    ivec2 tile=tile_id();
    int col=tile.x*16+x, row=tile.y*16+y;
#ifdef INTERIOR_TILE
    const bool valid = true;
#else
    bool valid = row<p.h/2 && col<p.w/2;
#endif
    int index=row*(p.w/2)+col;
    uint a=0,b=0,c=0,d=0;
    vec2 pair=vec2(0);
    for(int i=0;i<4;++i) {
        vec2 lo=vec2(load_shared(y,(x+i)*2));
        vec2 hi=vec2(load_shared(y,(x+i)*2+1));
        vec4 v=vec4(lo.x,hi.x,lo.y,hi.y)*vec4(p.dcInv,p.inv,p.inv,p.hhInv);
        ivec4 q=ivec4(clamp(v+sign(v)*vec4(0.5,0.18,0.18,0.18),-127.,127.));
        a=bitfieldInsert(a,uint(q.x),8*i,8);
        b=bitfieldInsert(b,uint(q.y),8*i,8);
        c=bitfieldInsert(c,uint(q.z),8*i,8);
        d=bitfieldInsert(d,uint(q.w),8*i,8);
        pair[i&1]=lo.x;
        if (valid && !finalLevel && (i&1)==1)
            ll[(p.llBase+index+i)/2]=packHalf2x16(pair);
    }
    int blocks=(p.w+31)/32;
    int size=blocks*((p.h+31)/32)*64;
    int pos=p.dstBase/4+64*(blocks*(row/16)+col/16)+4*y+x/4;
    if (!valid) { a=0; b=0; c=0; d=0; }
    dst[pos]=b;
    dst[pos+size]=c;
    dst[pos+2*size]=d;
    if (finalLevel) dst[pos+3*size]=a;
}
