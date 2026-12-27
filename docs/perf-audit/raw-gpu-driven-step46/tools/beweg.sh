#!/bin/bash
# beweg.sh <rhi> [scene view prefix step]: moved objects under TAA; cpu, cpu2 (control), whole, null (the clusters at almost no error, so what differs is the path, not the detail)
P=/f/hwcat-venv/Scripts/python.exe; R=$1 S=${2:-dorf} V=${3:-nah} N=${4:-P1} ST=${5:-0.3}; cd /f/hw384x; export PYTHONIOENCODING=utf-8; L=$R-$S-$V-neu-neu-nvidia-bew
for k in cpu cpu2 whole null; do
  e="HE_DUMP_MOVER=$ST:$N"
  case $k in cpu*) e="$e HE_GPU_CULL=0 HE_CLUSTER_LOD=0";; whole) e="$e HE_CLUSTER_LOD=0";; null) e="$e HE_CLUSTER_POOL_MB=3000 HE_CLUSTER_ERROR_PX=0.00001 HE_CLUSTER_SHADOW_TEXELS=0.0001";; esac
  $P wit.py $R $S $V --proj kat_neu --ed neu --gpu nvidia --pic --cap 160 --tag bew.$k --set AntiAliasing=3 $e | grep -o "clu_[^,]*,\|'rc': .\|'val': .*'errors': [0-9]*" | tr '\n' ' '; echo $k
done
for k in cpu2 whole null; do $P png.py --diff $L.cpu-pic-r1 $L.$k-pic-r1; done
