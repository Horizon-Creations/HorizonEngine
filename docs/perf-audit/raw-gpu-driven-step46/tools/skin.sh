#!/bin/bash
# skin.sh <rhi>: the skinned dense column (step 24, witness 4) with this build: classic, its control, the cut, a coarse cut; then under TAA
P=/f/hwcat-venv/Scripts/python.exe; R=$1; cd /f/hw384x; export PYTHONIOENCODING=utf-8 HE_AB_EDITOR='F:\hw384b\deploy\Editor\HorizonEditor.exe' HE_AB_SCENE=none
B="HE_DUMP_SKINTEST=0.5 HE_DUMP_SKINDENSE=192 HE_DUMP_SKINFLOOR=1 HE_DUMP_GI=0 HE_D3D_ADAPTER=nvidia HE_CLUSTER_DERIVE=0"
for k in ${K:-classic classic2 cut coarse tclassic tcut tnovel}; do
  e="$B"; case $k in t*) e="${B/SKINTEST=0.5/SKINTEST=2} HE_DUMP_AA=3";; esac
  case $k in *classic*) e="$e HE_CLUSTER_LOD=0";; coarse) e="$e HE_CLUSTER_LOD=1 HE_CLUSTER_ERROR_PX=64";; tnovel) e="$e HE_CLUSTER_LOD=1 HE_TAA_SKINVEL=0";; *) e="$e HE_CLUSTER_LOD=1";; esac
  $P clu.py skin-$R-$k $R $e
done
I=F:/hw384x/img/skin-$R
for p in "classic classic2" "classic cut" "classic coarse" "tclassic tcut" "tcut tnovel"; do set -- $p; $P png.py --diff $I-$1.ppm $I-$2.ppm; done
