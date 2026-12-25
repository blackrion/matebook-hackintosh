#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build IntelXe.kext (kernel/IntelXe) and IntelXeFB.kext (kernel/IntelXeFB): plain IOKit kexts, no Lilu, with the MacKernelSDK.

Usage: build.py [--debug] [--release] [--with-probe-guc] [--no-probe-guc] [--output DIR] [--sdk DIR] [--firmware DIR] [--only IntelXe|IntelXeFB]
       (default output: <repo>/build)

IntelXe.kext and IntelXeFB.kext are built -O2 -g with INTELXE_DEBUG=0 by default; --debug builds them -O0 with
INTELXE_DEBUG=1 (destructive bring-up steps, batch dump sysctls, and debug-only fault injection knobs); --release is
kept for old command lines.

XeProbe (xe_probe.cpp, docs/PROBE-MODE.md) is a second personality of IntelXe.kext: it attaches only to the device the
boot-arg xeprobe=0xDEVICE names. Extra GuC images for the 7 non-BMG probe families (stems tgl, adlp, dg1, dg2, mtl,
lnl, ptl; firmware/fetch.sh --probe, about 2.4 MB in all) are omitted by default (equivalent to --no-probe-guc) and
embedded only when --with-probe-guc is explicitly passed. Battlemage uses the image below. A missing image only makes
stage 3 report it.

MacKernelSDK (https://github.com/acidanthera/MacKernelSDK, APSL-2.0) is a build dependency and is not vendored: pass
--sdk, set MACKERNELSDK, or clone it to <repo>/external/MacKernelSDK.

Meteor Lake requires i915/mtl_guc_70.bin pinned by probe-guc.sha256 and i915/mtl_huc_gsc.bin (HuC 8.5.4), also with --no-probe-guc.
The Battlemage GuC firmware is built in from bmg_guc_70.bin (linux-firmware xe/bmg_guc_70.bin) and the HuC firmware from
bmg_huc.bin (xe/bmg_huc.bin, HuC 8.2.10, GSC CPD layout), both checked by sha256. They are Intel's redistributable
binaries under LICENSE.xe and are not in git: run firmware/fetch.sh first (or pass --firmware DIR).
"""
import argparse,json,os,sys
from pathlib import Path
HERE=Path(__file__).resolve().parent          # kernel/IntelXe
BUILD_PY=Path(__file__).resolve()
REPO=HERE.parent.parent
FBDIR=HERE.parent/'IntelXeFB'                    # kernel/IntelXeFB
VER=(REPO/'VERSION').read_text().strip()       # the release that last rebuilt the kext
GUC='bmg_guc_70.bin'
GUC_SHA='de81c75f46a127c33cd59f604d800e9ffc7ed3495967ba0d8767cd6985ab398b'  # GuC 70.72.1
MTL_HUC='mtl_huc_gsc.bin'
MTL_HUC_SHA='3ea23f39e946122d1446565d1a07c0866bf3e3c8819b43134925371d877ca4cd'
MTL_DMC='mtl_dmc.bin'
MTL_DMC_SHA='1b3b826195d50fae6611d29e0eb348e641a3ada3e0436ee0b987124f47a0e0db'  # DMC 2.23 (Display 14.00)
HUC='bmg_huc.bin'
HUC_SHA='747452aa8c4ed7760c68a80f3d913eafde9304d6f4db481e3f2aebb0a818bf15'  # HuC 8.2.10
# BMG-G31 (Arc Pro B70; xe_platform.cpp kIdsBMGG31): not supported, so not in the IOPCIMatch of the supported cards. Both
# kexts match it in a personality of its own ("<kext>-G31"); IntelXe::start refuses it unless the tester boot-arg
# -intelxe_allow_g31 is set (the entry's testerBootArg), and IntelXeFB attaches only after IntelXe brought the card up
# (IntelXeReady). tools/parity/devices.py checks these ids against the kernel's G31 entry.
MTL_TESTER_MATCH='0x7d558086'
G31_TESTER_MATCH='0xe2208086 0xe2218086 0xe2228086 0xe2238086'
def run(cmd):
 import subprocess
 subprocess.run([str(x) for x in cmd],check=True,cwd=HERE)
def write_if_changed(path:Path,text:str)->bool:
 if path.is_file() and path.read_text()==text: return False
 path.write_text(text)
 return True
def write_bytes_if_changed(path:Path,data:bytes)->bool:
 if path.is_file() and path.read_bytes()==data: return False
 path.write_bytes(data)
 return True
_HERE_STR=str(HERE)
def parse_depfile(dep_path:Path):
 try:
  raw=dep_path.read_text(encoding='utf-8',errors='replace')
 except OSError:
  return None
 raw=raw.replace('\\\r\n',' ').replace('\\\n',' ')
 if '\\' not in raw:
  parts=raw.split(':',1)
  if len(parts)!=2: return None
  return [tok if os.path.isabs(tok) else os.path.join(_HERE_STR,tok) for tok in parts[1].split()]
 colon=-1
 i=0
 n=len(raw)
 while i<n:
  ch=raw[i]
  if ch=='\\' and i+1<n:
   i+=2
   continue
  if ch==':':
   colon=i
   break
  i+=1
 if colon<0: return None
 rest=raw[colon+1:]
 deps=[]
 buf=[]
 i=0
 n=len(rest)
 while i<n:
  ch=rest[i]
  if ch=='\\' and i+1<n and rest[i+1] in (' ','\t','\\','#',':'):
   buf.append(rest[i+1])
   i+=2
   continue
  if ch in (' ','\t','\r','\n'):
   if buf:
    tok=''.join(buf)
    buf=[]
    deps.append(tok if os.path.isabs(tok) else os.path.join(_HERE_STR,tok))
   i+=1
   continue
  buf.append(ch)
  i+=1
 if buf:
  tok=''.join(buf)
  deps.append(tok if os.path.isabs(tok) else os.path.join(_HERE_STR,tok))
 return deps
def _cached_mtime(path_str:str,cache:dict):
 m=cache.get(path_str,-1)
 if m!=-1: return m
 try:
  m=os.stat(path_str).st_mtime_ns
 except OSError:
  m=None
 cache[path_str]=m
 return m
def tu_up_to_date(src:Path,obj:Path,dep:Path,cmd_stamp:Path,cmd_sig:str,build_py_mtime:int,mtime_cache:dict)->bool:
 try:
  obj_mtime=os.stat(obj).st_mtime_ns
  if obj_mtime<build_py_mtime: return False
  src_mtime=_cached_mtime(str(src),mtime_cache)
  if src_mtime is None or src_mtime>obj_mtime: return False
  if cmd_stamp.read_text()!=cmd_sig: return False
 except OSError:
  return False
 deps=parse_depfile(dep)
 if deps is None: return False
 for d in deps:
  dm=_cached_mtime(d,mtime_cache)
  if dm is None or dm>obj_mtime: return False
 return True
def load_fw_cache(cache_path:Path)->dict:
 try:
  data=json.loads(cache_path.read_text())
  return data if isinstance(data,dict) else {}
 except (OSError,ValueError):
  return {}
def fw_digest_cached(src:Path,cache:dict):
 st=src.stat()
 key=str(src)
 ent=cache.get(key)
 if isinstance(ent,dict) and ent.get('size')==st.st_size and ent.get('mtime_ns')==st.st_mtime_ns and isinstance(ent.get('sha256'),str):
  return ent['sha256'],st.st_size,None,False
 import hashlib
 fw=src.read_bytes()
 h=hashlib.sha256(fw).hexdigest()
 cache[key]={'size':st.st_size,'mtime_ns':st.st_mtime_ns,'sha256':h}
 return h,st.st_size,fw,True
def main():
 p=argparse.ArgumentParser(description=__doc__,formatter_class=argparse.RawDescriptionHelpFormatter,allow_abbrev=False)
 p.add_argument('--release',action='store_true',help='no effect: both kexts are -O2 unless --debug')
 p.add_argument('--with-probe-guc',action='store_true',help='embed the 7-family XeProbe GuC images from --firmware (firmware/fetch.sh --probe)')
 p.add_argument('--no-probe-guc',action='store_true',help='backward-compatible no-op (7-family XeProbe GuC images are omitted by default; use --with-probe-guc to enable)')
 p.add_argument('--debug',action='store_true',help='IntelXe and IntelXeFB at -O0 with INTELXE_DEBUG=1')
 p.add_argument('-o','--output',type=Path,default=REPO/'build')
 p.add_argument('--sdk',type=Path,default=Path(os.environ.get('MACKERNELSDK',REPO/'external/MacKernelSDK')),
  help='MacKernelSDK checkout (default: $MACKERNELSDK or <repo>/external/MacKernelSDK)')
 p.add_argument('--firmware',type=Path,default=REPO/'firmware',help='directory with mtl_guc_70.bin, bmg_guc_70.bin and bmg_huc.bin')
 p.add_argument('--only',choices=['IntelXe','IntelXeFB'],help='build one kext only')
 p.add_argument('--surfvram',type=int,choices=range(0,4),help='IntelXeSurfVramDefault in the personality: debug.intelxe.surfvram at boot (boot-arg intelxe_surfvram=N wins)')
 a=p.parse_args();out=a.output.resolve()
 sdk=a.sdk.resolve()
 if not (sdk/'Headers').is_dir() or not (sdk/'Library/x86_64/libkmod.a').is_file():
  sys.exit(f'MacKernelSDK not found at {sdk}: pass --sdk, set MACKERNELSDK, or clone it to {REPO/"external/MacKernelSDK"}')
 objdir=out/'obj';objdir.mkdir(parents=True,exist_ok=True)
 build_py_mtime=BUILD_PY.stat().st_mtime_ns
 # Standard macOS x86_64 IOKit kext C++ flags.
 base=['xcrun','clang++','-arch','x86_64','-std=c++17','-g','-fapple-kext','-fno-exceptions','-fno-rtti',
  '-fno-stack-protector','-fno-builtin','-fno-asynchronous-unwind-tables','-mno-red-zone','-nostdinc','-DKERNEL','-DKERNEL_PRIVATE',
  '-D__APPLE__','-D__MACH__','-I'+str(sdk/'Headers'),'-mmacosx-version-min=10.6','-DAPPLE_KEXT_ASSERTIONS=1',
  '-DDRIVER_PRIVATE','-DAPPLE','-DNeXT','-fno-common','-Wall','-Wextra','-Wno-unused-parameter','-Wno-deprecated-declarations',
  '-fdebug-compilation-dir=.']
 if a.only in (None,'IntelXe'):
  fw_cache_path=objdir/'fw_sha_cache.json'
  fw_cache=load_fw_cache(fw_cache_path)
  fw_cache_dirty=False
  pins={}
  for line in (REPO/'firmware/probe-guc.sha256').read_text().splitlines():
   w=line.split()
   if len(w)==3 and not line.startswith('#'): pins[Path(w[1]).name]=(w[0],w[2])
  mtl='mtl_guc_70.bin'
  fw_dir=a.firmware.resolve()
  for fwname,sha,name,inc in ((mtl,pins[mtl][0],'kMtlGucFw','mtl_guc_fw.inc'),
                              (MTL_HUC,MTL_HUC_SHA,'kMtlHucFw','mtl_huc_fw.inc'),
                              (GUC,GUC_SHA,'kGucFw','guc_fw.inc'),(HUC,HUC_SHA,'kHucFw','huc_fw.inc')):
   src=fw_dir/fwname
   if not src.is_file(): sys.exit(f'{src} is missing: run firmware/fetch.sh first')
   h,_,fw,dirty=fw_digest_cached(src,fw_cache)
   fw_cache_dirty=fw_cache_dirty or dirty
   if h!=sha: sys.exit(f'{src}: unexpected sha256')
   inc_path=objdir/inc
   stamp_path=objdir/(inc+'.sha256')
   stamp=f'{sha}:{fwname}:{name}\n'
   if not (inc_path.is_file() and stamp_path.is_file() and stamp_path.read_text()==stamp):
    if fw is None:
     import hashlib
     fw=src.read_bytes()
     if hashlib.sha256(fw).hexdigest()!=sha: sys.exit(f'{src}: unexpected sha256')
    linkage='extern' if fwname==mtl else 'static'
    inc_path.write_text(f'{linkage} const uint8_t {name}[] __attribute__((aligned(16))) = {{\n'+
     '\n'.join(','.join(str(b) for b in fw[i:i+64])+',' for i in range(0,len(fw),64))+f'\n}};\nstatic const uint32_t {name}Size = {len(fw)};\n'+
     f'static const char {name}Name[] = "{fwname}";\n')   # IntelXe::start: the platform descriptor must name this file
    stamp_path.write_text(stamp)
  # XeProbe: 7-family GuC images are omitted by default (equivalent to --no-probe-guc) to keep IntelXe.kext lean.
  # Pass --with-probe-guc to embed whatever <stem>_guc_70.bin images exist in --firmware (firmware/fetch.sh --probe).
  embed_probe_guc=a.with_probe_guc and not a.no_probe_guc
  probe=[]
  probe_sig=[]
  if embed_probe_guc:
   for stem in ('tgl','adlp','dg1','dg2','mtl','lnl','ptl'):
    f=fw_dir/f'{stem}_guc_70.bin'
    if f.exists():
     h,sz,fw,dirty=fw_digest_cached(f,fw_cache)
     fw_cache_dirty=fw_cache_dirty or dirty
     probe.append((stem,f,sz,fw));probe_sig.append(f'{stem}:{h}');pin=pins.get(f.name)
     how=f'the pinned GuC {pin[1]}' if pin and pin[0]==h else f'NOT the pinned image (sha256 {h})' if pin else f'sha256 {h}'
     print(f'XeProbe GuC image {f.name}: {sz} bytes, {how}')
   present_stems={s for s,_,_,_ in probe}
   missing=[s for s in ('tgl','adlp','dg1','dg2','mtl','lnl','ptl') if s not in present_stems]
   if missing: print(f'XeProbe: no GuC image for {", ".join(missing)} (stage 3 says so there; firmware/fetch.sh --probe)')
   if missing and a.release:
    sys.exit(f'--release --with-probe-guc: XeProbe GuC image(s) missing for {", ".join(missing)}: run firmware/fetch.sh --probe (into the --firmware directory)')
  if fw_cache_dirty:
   fw_cache_path.write_text(json.dumps(fw_cache,sort_keys=True))
  probe_stems=' '.join(s for s,_,_,_ in probe)
  probe_inc=objdir/'xe_probe_fw.inc'
  probe_stamp=objdir/'xe_probe_fw.inc.sha256'
  probe_stamp_val=('\n'.join(probe_sig)+'\n') if embed_probe_guc else 'disabled\n'
  if not (probe_inc.is_file() and probe_stamp.is_file() and probe_stamp.read_text()==probe_stamp_val):
   inc='struct XpFw { const char *name; const uint8_t *data; uint32_t size; };\n'
   for stem,f,sz,fw in probe:
    if stem=='mtl':
     inc+='extern const uint8_t kMtlGucFw[];\n#define kXpFw_mtl kMtlGucFw\n'
     continue
    if fw is None: fw=f.read_bytes()
    inc+=f'static const uint8_t kXpFw_{stem}[] __attribute__((aligned(16))) = {{\n'+'\n'.join(','.join(str(b) for b in fw[i:i+64])+',' for i in range(0,len(fw),64))+'\n};\n'
   inc+='static const XpFw kXpFw[] = {'+''.join(f'{{"{s}", kXpFw_{s}, {sz}}},' for s,_,sz,_ in probe)+'{nullptr, nullptr, 0}};\n'
   inc+=f'static const uint32_t kXpFwCount = {len(probe)};\n'
   probe_inc.write_text(inc)
   probe_stamp.write_text(probe_stamp_val)
 mtime_cache={}
 def kext(name,ident,srcs,libs,personality,extra={},ioclass=None,opt=[],more={},extra_inc=[]):
  # kmod_info: what Xcode generates for a kext (KMOD_EXPLICIT_DECL plus the C++ runtime hooks libkmod.a calls).
  bundle=out/f'{name}.kext/Contents';(bundle/'MacOS').mkdir(parents=True,exist_ok=True)
  info_c=objdir/f'{name}_kmod_info.c'
  write_if_changed(info_c,'#include <mach/kmod.h>\n'
   'extern kern_return_t _start(kmod_info_t *, void *);\nextern kern_return_t _stop(kmod_info_t *, void *);\n'
   f'extern kern_return_t {name}_start(kmod_info_t *, void *);\nextern kern_return_t {name}_stop(kmod_info_t *, void *);\n'
   f'__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL({ident}, "{VER}", _start, _stop)\n'
   f'__private_extern__ kmod_start_func_t *_realmain = {name}_start;\n__private_extern__ kmod_stop_func_t *_antimain = {name}_stop;\n'
   '__private_extern__ int _kext_apple_cc = __APPLE_CC__;\n')
  jobs=[]
  objects=[]
  for src in srcs:
   src_path=Path(src) if isinstance(src,Path) else (HERE/src)
   obj=objdir/(src_path.stem+'.o');dep=obj.with_suffix('.d');cmd_stamp=obj.with_suffix('.cmd')
   objects.append(obj)
   cmd=base+extra_inc+opt+['-MMD','-MF',str(dep),'-c',src_path,'-o',obj]
   cmd_sig=json.dumps([str(x) for x in cmd])
   if not tu_up_to_date(src_path,obj,dep,cmd_stamp,cmd_sig,build_py_mtime,mtime_cache):
    jobs.append((cmd,cmd_stamp,cmd_sig))
  info_obj=objdir/f'{name}_kmod_info.o';info_dep=info_obj.with_suffix('.d');info_stamp=info_obj.with_suffix('.cmd')
  objects.append(info_obj)
  info_cmd=cflags+opt+['-MMD','-MF',str(info_dep),'-c',info_c,'-o',info_obj]
  info_sig=json.dumps([str(x) for x in info_cmd])
  if not tu_up_to_date(info_c,info_obj,info_dep,info_stamp,info_sig,build_py_mtime,mtime_cache):
   jobs.append((info_cmd,info_stamp,info_sig))
  if jobs:
   import concurrent.futures
   max_workers=max(1,min(len(jobs),int(os.environ.get('BUILD_JOBS') or (os.cpu_count() or 4))))
   def compile_tu(item):
    cmd,stamp_path,sig=item
    run(cmd)
    stamp_path.write_text(sig)
   with concurrent.futures.ThreadPoolExecutor(max_workers=max_workers) as pool:
    for fut in [pool.submit(compile_tu,j) for j in jobs]: fut.result()
  exe=bundle/f'MacOS/{name}'
  libkmod=sdk/'Library/x86_64/libkmod.a'
  info=dict(CFBundleIdentifier=ident,CFBundleExecutable=name,CFBundleName=name,CFBundlePackageType='KEXT',CFBundleVersion=VER,
   CFBundleShortVersionString=VER,OSBundleCompatibleVersion='0.1.0',OSBundleLibraries=libs,
   IOKitPersonalities={name:dict(CFBundleIdentifier=ident,IOClass=ioclass or name,IOProviderClass='IOPCIDevice',IOPCIMatch='0xe20b8086 0xe20c8086 0xe2118086 0xe2128086',**personality),
    f'{name}-G31':dict(CFBundleIdentifier=ident,IOClass=ioclass or name,IOProviderClass='IOPCIDevice',IOPCIMatch=G31_TESTER_MATCH,**personality),
    **{k:dict(CFBundleIdentifier=ident,**v) for k,v in more.items()}},**extra)
  plist_path=bundle/'Info.plist'
  plist_stamp=objdir/f'{name}.plist.sig'
  plist_sig=json.dumps(info,sort_keys=True)
  if plist_path.is_file() and plist_stamp.is_file() and plist_stamp.read_text()==plist_sig and os.stat(plist_path).st_mtime_ns>=build_py_mtime:
   plist_changed=False
  else:
   import plistlib
   plist_changed=write_bytes_if_changed(plist_path,plistlib.dumps(info))
   plist_stamp.write_text(plist_sig)
  link_stamp=objdir/f'{name}.link'
  link_sig=json.dumps({'ver':VER,'ident':ident,'libkmod':str(libkmod),'objs':[o.name for o in objects]})
  needs_link=bool(jobs) or not exe.is_file() or not link_stamp.is_file() or link_stamp.read_text()!=link_sig
  if not needs_link:
   exe_mtime=os.stat(exe).st_mtime_ns
   if exe_mtime<build_py_mtime or exe_mtime<os.stat(libkmod).st_mtime_ns or any(os.stat(o).st_mtime_ns>exe_mtime for o in objects):
    needs_link=True
  if needs_link:
   import subprocess
   run(['xcrun','ld','-arch','x86_64','-kext','-undefined','dynamic_lookup','-no_fixup_chains','-macos_version_min','10.6','-o',exe,*objects,libkmod])
   run(['xcrun','strip','-S',exe])
   syms=subprocess.check_output(['xcrun','nm','-u',str(exe)],text=True)
   assert not any(x in syms for x in ['chkstk_darwin','___memcpy_chk']), 'userspace ABI imported'
   link_stamp.write_text(link_sig)
  print(out/f'{name}.kext')
  return needs_link or plist_changed
 cflags=['xcrun','clang','-std=c11']+[x for x in base[2:] if x not in('-std=c++17','-fapple-kext','-fno-rtti','-fno-exceptions')]
 libs={x:'10.0.0' for x in ['com.apple.kpi.bsd','com.apple.kpi.iokit','com.apple.kpi.libkern','com.apple.kpi.mach','com.apple.kpi.unsupported']}
 libs['com.apple.iokit.IOPCIFamily']='1.1'
 intelxeopt=['-O0','-DINTELXE_DEBUG=1'] if a.debug else ['-O2','-DINTELXE_DEBUG=0','-Wframe-larger-than=3072']
 if a.only in (None,'IntelXe'):
  intelxepers=dict(IOProbeScore=5000)
  if a.surfvram is not None: intelxepers['IntelXeSurfVramDefault']=a.surfvram
  # XeProbe: offered every Intel PCI device, in its own match category (beside any other driver); XeProbe::probe declines
  # all but the display function the boot-arg xeprobe=0xDEVICE names, so without that boot-arg it attaches nowhere.
  xeprobe=dict(IOClass='XeProbe',IOProviderClass='IOPCIDevice',IOPCIMatch='0x00008086&0x0000ffff',IOMatchCategory='XeProbe',IOProbeScore=0,
   XeProbeGuC=probe_stems)   # the families whose GuC image is built in (release/package.sh checks all seven)
  kext('IntelXe','io.github.yusufklncc.IntelXe',['IntelXe.cpp','xe_core.cpp','xe_vram.cpp','IntelXeClient.cpp','xe_probe.cpp','xe_fd.cpp',
   'xe_platform.cpp','xe_uapi_args.cpp','xe_aspm.cpp'],libs,intelxepers,
   dict(OSBundleRequired='Root'),opt=intelxeopt,more={'XeProbe':xeprobe,'IntelXe-MTL':dict(IOClass='IntelXe',IOProviderClass='IOPCIDevice',IOPCIMatch=MTL_TESTER_MATCH,**intelxepers)},
   extra_inc=['-I'+str(objdir)])
 # IntelXeFB links IOGraphicsFamily, so it goes into the AuxKC (/Library/Extensions + kmutil), not OpenCore.
 # IOMatchCategory IOFramebuffer lets it sit on the GPU beside IntelXe and NMXAccel. It matches at boot from the AuxKC
 # (2026-10-29, "boot1": no more IOPropertyMatch intelxe-fb-armed / LaunchDaemon load); off with -intelxe_nofb or in safe mode.
 fblibs={x:'10.0.0' for x in ['com.apple.kpi.bsd','com.apple.kpi.iokit','com.apple.kpi.libkern','com.apple.kpi.mach']}
 fblibs.update({'com.apple.iokit.IOPCIFamily':'1.1','com.apple.iokit.IOGraphicsFamily':'1.0.0'})
 if a.only in (None,'IntelXeFB'):
  # Embed pinned Meteor Lake Display 14.00 DMC into IntelXeFB.kext when present in --firmware (keeps IntelXe.kext
  # and Battlemage outputs untouched; sha256 mismatch fails closed).
  fb_fw_cache_path=objdir/'fw_sha_cache.json'
  fb_fw_cache=load_fw_cache(fb_fw_cache_path)
  fb_fw_dir=a.firmware.resolve()
  dmc_src=fb_fw_dir/MTL_DMC
  dmc_inc=objdir/'mtl_dmc_fw.inc'
  dmc_stamp=objdir/'mtl_dmc_fw.inc.sha256'
  if dmc_src.is_file():
   h,_,fw,dirty=fw_digest_cached(dmc_src,fb_fw_cache)
   if dirty: fb_fw_cache_path.write_text(json.dumps(fb_fw_cache,sort_keys=True))
   if h!=MTL_DMC_SHA: sys.exit(f'{dmc_src}: unexpected sha256')
   stamp=f'{MTL_DMC_SHA}:{MTL_DMC}:kMtlDmcFw\n'
   if not (dmc_inc.is_file() and dmc_stamp.is_file() and dmc_stamp.read_text()==stamp):
    if fw is None:
     import hashlib
     fw=dmc_src.read_bytes()
     if hashlib.sha256(fw).hexdigest()!=MTL_DMC_SHA: sys.exit(f'{dmc_src}: unexpected sha256')
    dmc_inc.write_text('static const uint8_t kMtlDmcFw[] __attribute__((aligned(16))) = {\n'+
     '\n'.join(','.join(str(b) for b in fw[i:i+64])+',' for i in range(0,len(fw),64))+f'\n}};\nstatic const uint32_t kMtlDmcFwSize = {len(fw)};\n'+
     f'static const char kMtlDmcFwName[] = "{MTL_DMC}";\nstatic const bool kMtlDmcFwEmbedded = true;\n')
    dmc_stamp.write_text(stamp)
  else:
   print(f'IntelXeFB: {MTL_DMC} not found in {fb_fw_dir} (run firmware/fetch.sh); building without embedded MTL DMC')
   stamp=f'missing:{MTL_DMC}\n'
   if not (dmc_inc.is_file() and dmc_stamp.is_file() and dmc_stamp.read_text()==stamp):
    dmc_inc.write_text(f'static const uint8_t kMtlDmcFw[1] = {{0}};\nstatic const uint32_t kMtlDmcFwSize = 0;\n'+
     f'static const char kMtlDmcFwName[] = "{MTL_DMC}";\nstatic const bool kMtlDmcFwEmbedded = false;\n')
    dmc_stamp.write_text(stamp)
  # IOPropertyMatch IntelXeReady: on macOS 26 the card can drop off the bus in the first seconds of boot; IntelXe.kext sets
  # IntelXeReady on the PCI device and re-registers it once bring-up succeeded, so the framebuffer matches only then.
  fbpers=dict(IOProbeScore=60000,IOMatchCategory='IOFramebuffer',IOPropertyMatch=dict(IntelXeReady=True))
  fb_changed=kext('IntelXeFB','io.github.yusufklncc.IntelXeFB',[FBDIR/'IntelXeFB.cpp',FBDIR/'IntelXeLink.cpp',FBDIR/'IntelXeEdid.cpp'],fblibs,
   fbpers,ioclass='IntelXeFramebuffer',
   more={'IntelXeFB-MTL':dict(IOClass='IntelXeFramebuffer',IOProviderClass='IOPCIDevice',IOPCIMatch=MTL_TESTER_MATCH,**fbpers)},
   opt=['-O0','-DINTELXE_DEBUG=1'] if a.debug else ['-O2','-DINTELXE_DEBUG=0','-Wframe-larger-than=3072'],
   extra_inc=['-I'+str(objdir)])
  # /Library/Extensions: install.sh refuses an unsigned binary, so the kext is signed ad hoc here (IntelXe.kext stays
  # unsigned: OpenCore injects it)
  fb_kext=out/'IntelXeFB.kext'
  fb_exe=fb_kext/'Contents/MacOS/IntelXeFB'
  fb_plist=fb_kext/'Contents/Info.plist'
  fb_sig_res=fb_kext/'Contents/_CodeSignature/CodeResources'
  sign_stamp=objdir/'IntelXeFB.codesign'
  def _sign_state():
   es,ps=fb_exe.stat(),fb_plist.stat()
   return f'{es.st_mtime_ns}:{es.st_size}:{ps.st_mtime_ns}:{ps.st_size}\n'
  if fb_changed or not fb_sig_res.is_file() or not sign_stamp.is_file() or sign_stamp.read_text()!=_sign_state():
   run(['codesign','-f','-s','-',fb_kext])
   sign_stamp.write_text(_sign_state())
if __name__=='__main__':main()
