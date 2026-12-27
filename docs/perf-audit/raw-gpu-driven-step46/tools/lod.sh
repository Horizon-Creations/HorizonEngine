#!/bin/bash
# lod.sh <rhi> <proj> <scene> <view>: what of the cut-against-whole difference is the camera's, what the shadow's; "beide" = both cuts at (almost) no error must be ~0 px, "schub" = the whole mesh with the camera a third of a pixel to the side (the control)
P=/f/hwcat-venv/Scripts/python.exe; R=$1 J=$2 S=$3 V=$4; cd /f/hw384x; export PYTHONIOENCODING=utf-8; L=$R-$S-$V-${J#*_}-neu-nvidia-lod
O="--set AntiAliasing=0"; C="HE_CLUSTER_POOL_MB=3000"
run() { $P wit.py $R $S $V --proj $J --ed neu --gpu nvidia --pic --tag lod.$1 --cap 160 $O ${@:2} | grep -o "clu_[^,]*,\|'rc': ." | tr '\n' ' '; grep -ih "pool.*\(full\|too small\|overflow\)" raw/$L.$1-pic-r1.log | tail -1 | cut -c1-160; echo $1; }
run cpu HE_GPU_CULL=0 HE_CLUSTER_LOD=0; run cut $C; run nurSchatten $C HE_CLUSTER_ERROR_PX=0.01; run nurKamera $C HE_CLUSTER_SHADOW_TEXELS=0.001; run beide $C HE_CLUSTER_ERROR_PX=0.01 HE_CLUSTER_SHADOW_TEXELS=0.001
for k in cut nurSchatten nurKamera beide; do $P png.py --diff $L.cpu-pic-r1 $L.$k-pic-r1; done
Q=$($P -c "from mkscene import CAMS;import re;c=CAMS[re.sub(r'\d','','$S')]['$V'].split(',');c[3]=str(float(c[3])+0.00035);print(','.join(c))"); V=$Q; run schub HE_GPU_CULL=0 HE_CLUSTER_LOD=0; $P png.py --diff $L.cpu-pic-r1 $R-$S-$Q-${J#*_}-neu-nvidia-lod.schub-pic-r1
