#!/bin/bash
# Windows witness series for Thema 342 step 25. Each run: own scratch APPDATA, hidden window.
cd /f/hw342
export HE_SHOT_EDITOR='F:\hw342b\deploy\Editor\HorizonEditor.exe'
export HE_HIDDEN_WINDOW=1 HE_BACKGROUND_FPS=0 HE_SHOT_TIMEOUT=240
# Each run moves APPDATA, and with it Python's user site: without this Pillow is not found and no PNG is written.
export PYTHONUSERBASE=${PYTHONUSERBASE:-$(python -m site --user-base)}
out=F:/hw342b/shots; mkdir -p $out
sky="TOD=0.5 COVERAGE=0 CLOUDMODE=0"
cam="PITCH=0 CAMX=0 CAMY=2.6 CAMZ=0"
shot() { # name backend kv...
  local n=$1 b=$2; shift 2
  rm -rf $out/appdata; mkdir -p $out/appdata
  APPDATA='F:\hw342b\shots\appdata' python scripts/he_shot.py $out/widget-342-$n-${b,,}.png RHI=$b "$@"
  cp /f/hw342b/deploy/Editor/HorizonEngine.log $out/$n-${b,,}.log 2>/dev/null
}
for b in ${1:-D3D11 D3D12 Vulkan OpenGL Software}; do
  for t in effects effects-off materials blocks pause settings; do shot $t $b UITEST=$t $sky; done
  shot look-neon $b UITEST=look UILOOK=Neon $sky
  shot world $b UITEST=world $sky $cam
  shot world-live $b UITEST=world WORLDLIVE=1 FRAMES=120 $sky $cam
  shot world-lit $b UITEST=world WORLDLIT=1 FRAMES=240 $sky $cam
done
