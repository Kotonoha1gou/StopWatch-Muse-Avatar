#!/usr/bin/env python3
"""Test durations and silent margins with integer counts only. No USB."""
from pathlib import Path
import subprocess, tempfile, os
root=Path(__file__).resolve().parents[1]
p=(root/'source/chibi_provider.cpp').read_text()
crop=p[p.index('struct Bounds {'):p.index('bool hasNext(')]
body=r'''
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cassert>
#include <random>
namespace chibi {constexpr int Rate=24000;}
constexpr int F=224;
#include "fit.inc"
''' + crop + r'''
int main() {
    std::mt19937 rng(158);
    int success=0,pass=0;
    for(int n=3;n<=96;n++) for(int target=221;target<=257;target++) for(int run=0;run<10;run++){
        int v[96]={}, old[96]={};
        v[0]=1+rng()%20; v[n-1]=1+rng()%20;
        for(int k=target-v[0]-v[n-1];k>0;--k) v[1+rng()%(n-2)]++;
        std::copy_n(v,n,old);
        int total=target, sum=0;
        bool fitted=fitPhrase(n,v,total);
        if(fitted){++success;assert(target>F && target<=F+26 && total==F);}
        else {++pass;assert(target==total);}
        for(int j=0;j<n;j++) {
            assert(v[j]>=std::min(old[j],2) && v[j]<=old[j]);
            if(!fitted) assert(v[j]==old[j]);
            sum+=v[j];
        }
        assert(sum==total);
    }
    assert(success>1000 && pass>1000);
    int16_t pcm[24000]{};
    for(int i=0;i<4000;i+=37) for(int link=0;link<4;link++){
        pcm[i]=-1;pcm[23999-i]=1;
        Bounds b=bounds(pcm,24000,link&1,link&2);
        assert(b.start>=0 && b.start<=i && b.end<=24000 && b.end>23999-i);
        assert(b.start==((link&1)?std::clamp(i-288,0,1080):0));
        assert(24000-b.end==((link&2)?std::clamp(i-288,0,1080):0));
        pcm[i]=pcm[23999-i]=0;
    }
    printf("PASS %d timing cases (%d fit), zero-only trimming 436 cases\n",pass+success,success);
}
'''
with tempfile.TemporaryDirectory() as d:
    out=Path(d)/'test'
    subprocess.run([os.getenv('CXX','clang++'),'-std=c++17','-O1','-fsanitize=address,undefined','-fno-sanitize-recover=all','-I',root/'source/chibi_tts/core','-x','c++','-','-o',out],input=body,text=True,check=True)
    subprocess.run([out],check=True)
