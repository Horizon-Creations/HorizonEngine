#!/bin/bash
# sch.sh <scene> <view>: the shadow cut's error alone: the same camera cut, shadows at (almost) no error against 1/8, 1/4, 1/2 and 1 texel; "ohne" = no sun shadow detail at 4 texels (sensitivity)
P=/f/hwcat-venv/Scripts/python.exe; cd /f/hw384x; export PYTHONIOENCODING=utf-8; L=D3D12-$1-$2-neu-neu-nvidia-sch
for t in 0.001 0.125 0.25 0.5 1 4; do $P wit.py D3D12 $1 $2 --proj kat_neu --ed neu --gpu nvidia --pic --tag sch.$t --cap 100 --set AntiAliasing=0 HE_CLUSTER_POOL_MB=3000 HE_CLUSTER_SHADOW_TEXELS=$t | grep -o "'clu_shadow': [^,]*"; done
for t in 0.125 0.25 0.5 1 4; do $P png.py --diff $L.0.001-pic-r1 $L.$t-pic-r1; done
