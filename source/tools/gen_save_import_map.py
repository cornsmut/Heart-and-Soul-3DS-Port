#!/usr/bin/env python3
"""Write 3ds_port/src/3ds_save_import_map.h: where each byte of a Heart & Soul
GBA save's structures goes in the 3DS port's (hns698).

The GBA build uses -mabi=apcs-gnu, which rounds every struct to 4 bytes; the
3DS build does not. SaveBlock1 is 15,760 bytes on the GBA (the official
v2.0.6 ROM's own save layout table) and 15,724 on the 3DS, with most fields
at other offsets; SaveBlock3 is 52 against 48; SaveBlock2 and the PC boxes
are the same. The two layouts come from the debug info of one probe file
compiled both ways: with the GBA's compiler and flags (arm-none-eabi-gcc, a
real GCC: clang has no apcs-gnu struct rounding) and with the port's. Every
field of the port's structures must get its bytes, or the tool fails.

3ds_save_import.c checks the sizes at build time, so a change to a saved
structure stops the build until this is run again.

usage: gen_save_import_map.py [--gba-gcc arm-none-eabi-gcc] [--port-cc CC]
"""
import argparse, os, subprocess, sys, tempfile
from pathlib import Path
from elftools.elf.elffile import ELFFile

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "3ds_port" / "src" / "3ds_save_import_map.h"
NAMES = ["SaveBlock1", "SaveBlock2", "SaveBlock3", "PokemonStorage"]
PROBE = """#include "global.h"
#include "pokemon_storage_system.h"
struct SaveBlock1 gProbeSB1;
struct SaveBlock2 gProbeSB2;
struct SaveBlock3 gProbeSB3;
struct PokemonStorage gProbePS;
"""
GBA_FLAGS = ["-mthumb", "-mthumb-interwork", "-mabi=apcs-gnu", "-mtune=arm7tdmi", "-march=armv4t",
             "-std=gnu17", "-DMODERN=1", "-DTESTING=0", "-DPOKEMON_HNS",
             "-iquote", "include", "-iquote", "gflib", "-iquote", ".", "-g", "-c"]
PORT_FLAGS = ["-DPORTABLE", "-DPLATFORM_3DS", "-D__3DS__", "-DMODERN=1", "-DUBFIX", "-DPOKEMON_HNS",
              "-DTESTING=0", "-DPORT_EXPANSION", "-DPORT_BRIDGE",
              "-iquote", "3ds_port/compat", "-iquote", "3ds_port/include", "-iquote", "include",
              "-iquote", "include/constants", "-iquote", ".",
              "-march=armv6k", "-mtune=mpcore", "-mfloat-abi=hard", "-mtp=soft", "-O0", "-g",
              "-fstandalone-debug", "-std=gnu99", "-fsigned-char", "-fno-short-enums",
              "-Wno-error=incompatible-pointer-types", "-Wno-error=int-conversion", "-c"]
from elftools.elf.elffile import ELFFile
def types(path, names):
    f=ELFFile(open(path,'rb')); dw=f.get_dwarf_info(); out={}
    for cu in dw.iter_CUs():
        for die in cu.get_top_DIE().iter_children():
            if die.tag=='DW_TAG_structure_type' and 'DW_AT_name' in die.attributes and 'DW_AT_byte_size' in die.attributes:
                n=die.attributes['DW_AT_name'].value.decode()
                if n in names: out[n]=die
    return out
def strip(t):
    while t is not None and t.tag in ('DW_TAG_typedef','DW_TAG_const_type','DW_TAG_volatile_type'):
        t=t.get_DIE_from_attribute('DW_AT_type') if 'DW_AT_type' in t.attributes else None
    return t
def attr(d,k,default=None): return d.attributes[k].value if k in d.attributes else default
def count(t):
    n=1
    for c in t.iter_children():
        if c.tag=='DW_TAG_subrange_type':
            if 'DW_AT_count' in c.attributes: n*=c.attributes['DW_AT_count'].value
            elif 'DW_AT_upper_bound' in c.attributes: n*=c.attributes['DW_AT_upper_bound'].value+1
    return n
def size(t):
    t=strip(t)
    if t is None: return 0
    if 'DW_AT_byte_size' in t.attributes: return t.attributes['DW_AT_byte_size'].value
    if t.tag=='DW_TAG_pointer_type': return 4
    if t.tag=='DW_TAG_array_type': return count(t)*size(t.get_DIE_from_attribute('DW_AT_type'))
    return 0
def members(t):
    out=[]
    for m in t.iter_children():
        if m.tag!='DW_TAG_member': continue
        name=attr(m,'DW_AT_name',b'?').decode()
        off=attr(m,'DW_AT_data_member_location')
        bo=attr(m,'DW_AT_data_bit_offset'); bs=attr(m,'DW_AT_bit_size')
        if off is None and bo is not None: off=bo//8*0  # bitfield: offset carried in bits
        out.append((name, off or 0, bo, bs, strip(m.get_DIE_from_attribute('DW_AT_type'))))
    return out
memo={}
def desc(t):
    t=strip(t)
    if t is None: return ('void',)
    key=(id(t.cu), t.offset)
    if key in memo: return memo[key]
    if t.tag in ('DW_TAG_structure_type','DW_TAG_union_type'):
        r=(t.tag,size(t),tuple((n,o,bo,bs,desc(ty)) for n,o,bo,bs,ty in members(t)))
    elif t.tag=='DW_TAG_array_type':
        r=('arr',count(t),desc(t.get_DIE_from_attribute('DW_AT_type')))
    elif t.tag=='DW_TAG_pointer_type': r=('ptr',)
    elif t.tag=='DW_TAG_enumeration_type': r=('enum',size(t))
    else: r=(t.tag,size(t),attr(t,'DW_AT_encoding'))
    memo[key]=r; return r
STATE={'blocks':[]}
problems=[]
def walk(ta,oa,tb,ob,path):
    ta=strip(ta); tb=strip(tb)
    if desc(ta)==desc(tb):
        STATE['blocks'].append((oa,ob,size(ta),path)); return
    if ta.tag=='DW_TAG_array_type' and tb.tag=='DW_TAG_array_type' and count(ta)==count(tb):
        ea=strip(ta.get_DIE_from_attribute('DW_AT_type')); eb=strip(tb.get_DIE_from_attribute('DW_AT_type'))
        for i in range(count(ta)): walk(ea,oa+i*size(ea),eb,ob+i*size(eb),'%s[%d]'%(path,i))
        return
    if ta.tag=='DW_TAG_union_type' and tb.tag=='DW_TAG_union_type' and size(ta)==size(tb):
        saved=STATE['blocks']; ok=True
        for (n,o,bo,bs,ty),(n2,o2,bo2,bs2,ty2) in zip(members(ta),members(tb)):
            STATE['blocks']=[]; walk(ty,0,ty2,0,path+'|'+n)
            if n!=n2 or any(a!=b for a,b,s,p in STATE['blocks']): ok=False
        STATE['blocks']=saved
        if ok: STATE['blocks'].append((oa,ob,size(ta),path)); return
        problems.append((path,'union variants differ inside')); return
    if ta.tag=='DW_TAG_structure_type' and tb.tag=='DW_TAG_structure_type':
        ma={n:(o,bo,bs,ty) for n,o,bo,bs,ty in members(ta)}; mb={n:(o,bo,bs,ty) for n,o,bo,bs,ty in members(tb)}
        for n,(o,bo,bs,ty) in ma.items():
            if n not in mb: problems.append((path+'.'+n,'only in GBA')); continue
            o2,bo2,bs2,ty2=mb[n]
            if bo is not None or bo2 is not None:
                if bo is None or bo2 is None or bo%8!=bo2%8 or bs!=bs2 or bo%8+bs>8:
                    problems.append((path+'.'+n,'bitfield not byte-mappable %s %s %s %s'%(bo,bs,bo2,bs2)))
                else:
                    STATE['blocks'].append((oa+bo//8,ob+bo2//8,1,path+'.'+n))
                continue
            walk(ty,oa+o,ty2,ob+o2,path+'.'+n)
        for n in mb:
            if n not in ma: problems.append((path+'.'+n,'only in port'))
        return
    problems.append((path,'differs: %s / %s'%(ta.tag,tb.tag)))
def merge(bl):
    bl=sorted(bl); out=[]
    for a,b,s,p in bl:
        if out and out[-1][0]<=a<out[-1][0]+out[-1][2] and a-out[-1][0]==b-out[-1][1]:
            out[-1][2]=max(out[-1][2],a+s-out[-1][0]); continue
        if out and out[-1][0]+out[-1][2]==a and out[-1][1]+out[-1][2]==b: out[-1][2]+=s
        else: out.append([a,b,s])
    return out


def build_map(gba_o, port_o):
    A = types(gba_o, NAMES); B = types(port_o, NAMES); res = {}
    for n in NAMES:
        STATE['blocks'] = []; problems.clear()
        walk(A[n], 0, B[n], 0, n)
        if problems:
            sys.exit("gen_save_import_map: %s: %s" % (n, problems[:5]))
        m = merge(STATE['blocks'])
        cov = bytearray(size(B[n]))
        for a, b, s in m:
            if a + s > size(A[n]) or b + s > size(B[n]):
                sys.exit("gen_save_import_map: %s: a block runs past the end" % n)
            cov[b:b + s] = b"\1" * s
        res[n] = {"gba": size(A[n]), "port": size(B[n]), "map": m, "unmapped": cov.count(0)}
    return res

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--gba-gcc", default="arm-none-eabi-gcc")
    ap.add_argument("--port-cc", default=os.path.join(os.environ.get("DEVKITARM", "/opt/devkitpro/devkitARM"),
                                                      "bin", "arm-none-eabi-gcc"))
    args = ap.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "probe.c"
        src.write_text(PROBE)
        gba_o, port_o = Path(tmp) / "gba.o", Path(tmp) / "port.o"
        subprocess.run([args.gba_gcc] + GBA_FLAGS + [str(src), "-o", str(gba_o)], cwd=ROOT, check=True)
        subprocess.run([args.port_cc] + PORT_FLAGS + [str(src), "-o", str(port_o)], cwd=ROOT, check=True)
        res = build_map(gba_o, port_o)
    lines = ["/* Generated by tools/gen_save_import_map.py. Do not edit. */",
             "/* A Heart & Soul GBA save's structures (-mabi=apcs-gnu) onto the 3DS port's:",
             " * {GBA offset, port offset, bytes}. Bytes of the port's structures not listed",
             " * are padding. */", ""]
    for n in NAMES:
        r = res[n]
        up = {"SaveBlock1": "SB1", "SaveBlock2": "SB2", "SaveBlock3": "SB3", "PokemonStorage": "STORAGE"}[n]
        lines.append("#define CTR_IMPORT_GBA_%s_SIZE %d" % (up, r["gba"]))
        lines.append("#define CTR_IMPORT_PORT_%s_SIZE %d" % (up, r["port"]))
        lines.append("static const u16 sCtrImportMap%s[][3] = {" % up)
        for a, b, s in r["map"]:
            lines.append("    {%d, %d, %d}," % (a, b, s))
        lines.append("};")
        lines.append("")
        print("gen_save_import_map: %-15s GBA %5d, port %5d bytes, %3d blocks, %d port bytes of padding"
              % (n, r["gba"], r["port"], len(r["map"]), r["unmapped"]))
    OUT.write_text("\n".join(lines))
    print("gen_save_import_map: %s" % OUT.relative_to(ROOT))

if __name__ == "__main__":
    main()
