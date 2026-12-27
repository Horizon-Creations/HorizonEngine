#!/bin/bash
# [G=nvidia|amd] matrix.sh <rhi> <scene> <view> [modes...]: pictures cpu (HE_GPU_CULL=0), cpu2 (its control), whole (HE_CLUSTER_LOD=0), cut, cut with occlusion; then the differences
P=/f/hwcat-venv/Scripts/python.exe; R=$1 S=$2 V=$3; shift 3; cd /f/hw384x; G=${G:-nvidia}; export PYTHONIOENCODING=utf-8
declare -A M=( [plain]="--set AntiAliasing=0" [taa]="--set AntiAliasing=3" [gi]="--set AntiAliasing=0 --set GlobalIlluminationEnabled=true --set GIReflectionsEnabled=true" [ssr]="--set AntiAliasing=0 --set SSREnabled=true" )
for m in ${@:-plain taa gi ssr}; do
  L=$R-$S-$V-alt-neu-$G-$m
  for k in cpu cpu2 whole cut occ; do
    x=; case $k in cpu*) e="HE_GPU_CULL=0 HE_CLUSTER_LOD=0";; whole) e="HE_CLUSTER_LOD=0";; cut) e="HE_CLUSTER_POOL_MB=2000";; occ) e="HE_CLUSTER_POOL_MB=2000"; x="--set OcclusionCulling=true";; esac
    $P wit.py $R $S $V --ed neu --gpu $G --pic --tag $m.$k ${M[$m]} $x $e
  done
  for k in cpu2 whole cut; do $P png.py --diff $L.cpu-pic-r1 $L.$k-pic-r1; done
  $P png.py --diff $L.cut-pic-r1 $L.occ-pic-r1
done
