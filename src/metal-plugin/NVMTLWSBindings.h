/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once
#import <Foundation/Foundation.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// Only direct read-only 2D scalar texture arguments. The original Metal
// function is authoritative for the index. This is not a Vulkan binding mask.
static inline int wsArgNumber(id v, uint32_t limit) {
    if (![v isKindOfClass:NSNumber.class] || CFGetTypeID((__bridge CFTypeRef)v)==CFBooleanGetTypeID()) return -1;
    const char *t=[v objCType];
    if (!t || !t[0] || t[1] || !strchr("sSiIlLqQ",t[0]) || [v unsignedLongLongValue]>=limit) return -1;
    return [v intValue];
}
static inline uint32_t wsReadBindings(NSDictionary *r) {
    if (![r isKindOfClass:NSDictionary.class] || ![r[@"bindings"] isKindOfClass:NSArray.class]) return 0;
    uint32_t mask=0;
    for (NSDictionary *b in r[@"bindings"]) {
        if (![b isKindOfClass:NSDictionary.class] || ![b[@"kind"] isEqual:@"Texture"] ||
            ![b[@"access"] isEqual:@"Sampled"] || b[@"embedded_source"]!=NSNull.null ||
            wsArgNumber(b[@"param_index"],65536)<0) continue;
        int slot=wsArgNumber(b[@"metal_index"],32);
        NSDictionary *desc=b[@"descriptor"], *s=b[@"texture_shape"];
        if (slot<0 || ![desc isKindOfClass:NSDictionary.class] || ![s isKindOfClass:NSDictionary.class] ||
            wsArgNumber(desc[@"set"],1)!=0 || wsArgNumber(desc[@"binding"],64)!=32+slot || wsArgNumber(desc[@"count"],2)!=1 ||
            ![b[@"type_name"] isKindOfClass:NSString.class] || ![b[@"type_name"] hasPrefix:@"texture2d<"] ||
            ![s[@"dimension"] isEqual:@"D2"] || s[@"array_length"]!=NSNull.null ||
            s[@"storage_format"]!=NSNull.null || s[@"writable"]!=(__bridge id)kCFBooleanFalse || s[@"arrayed"]!=(__bridge id)kCFBooleanFalse ||
            s[@"array_ref"]!=(__bridge id)kCFBooleanFalse || s[@"multisampled"]!=(__bridge id)kCFBooleanFalse) continue;
        mask|=1u<<slot;
    }
    return mask;
}

// Match only the translator's known low-word address table path in the
// linked fragment module, before set retargeting. Unknown shapes stay cold.
// Each SSA id describes at most one stage of a texture lookup.
static inline uint32_t wsHeapSamples(const void *buf,size_t len) {
    if (!buf || ((uintptr_t)buf&3u) || (len&3u) || len<20 || len>4u*1024u*1024u) return 0;
    const uint32_t *words=buf;
    const uint32_t bound=words[3];
    if (words[0]!=0x07230203u || !bound || bound>65536) return 0;
    enum { WSConst=1,WSAddr,WSWord,WSIndex,WSHandle,WSImage,WSSampled };
    typedef struct { uint32_t value; uint8_t metadata,kind; } WSReg;
    WSReg *idmap=calloc(bound,sizeof(*idmap));
    if (!idmap) return 0;
    uint32_t used=0;
    for (size_t i=5;i<len/4;) {
        const uint32_t *a=words+i;
        const unsigned n=a[0]>>16, op=a[0]&65535;
        if (!n || n>len/4-i) { used=0; break; }
        i+=n;
        if (op==71 && n==4 && a[1] && a[1]<bound) { // OpDecorate
            if (a[2]==34) idmap[a[1]].metadata|=a[3]==0 ? 1 : a[3]==2 ? 2 : 16;
            if (a[2]==33) idmap[a[1]].metadata|=a[3]==640 ? 4 : a[3]==0 ? 8 : 32;
            continue;
        }
        if (n<4 || !a[2] || a[2]>=bound) continue;
        WSReg *dst=&idmap[a[2]];
        if (op==43 && n==4) { dst->kind=WSConst; dst->value=a[3]; continue; }
        if (!a[3] || a[3]>=bound) continue;
        const WSReg src=idmap[a[3]];
        if (op==65 && n==7 && src.metadata==5 && a[4]<bound && a[5]<bound && a[6]<bound) {
            WSReg k=idmap[a[5]], first=idmap[a[4]], last=idmap[a[6]];
            if (first.kind==WSConst && !first.value && last.kind==WSConst && !last.value &&
                k.kind==WSConst && k.value>=64 && k.value<96) {
                dst->kind=WSAddr; dst->value=1u<<(k.value-64);
            }
        } else if (op==61 && n==4 && (src.kind==WSAddr || src.kind==WSHandle)) {
            dst->kind=src.kind==WSAddr ? WSWord:WSImage; dst->value=src.value;
        } else if (op==199 && n==5 && src.kind==WSWord && a[4]<bound &&
                   idmap[a[4]].kind==WSConst && idmap[a[4]].value==131071) {
            dst->kind=WSIndex; dst->value=src.value;
        } else if (op==65 && n==5 && src.metadata==10 && a[4]<bound && idmap[a[4]].kind==WSIndex) {
            dst->kind=WSHandle; dst->value=idmap[a[4]].value;
        } else if (op==86 && n==5 && src.kind==WSImage) {
            dst->kind=WSSampled; dst->value=src.value;
        } else if (n>=5 && ((op==95 && src.kind==WSImage) ||
                            ((op==87 || op==88) && src.kind==WSSampled))) {
            used|=src.value;
        }
    }
    free(idmap);
    return used;
}
