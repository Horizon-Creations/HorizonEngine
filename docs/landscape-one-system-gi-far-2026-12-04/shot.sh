#!/bin/zsh
# usage: shot.sh NAME [KEY=VAL ...]   -> bed/raw/NAME.png (+ .log); extra KEY=VAL are exported as they are
B=/private/tmp/claude-501/s/609854732470/scratchpad/bed
W=/Users/connorjansen/VSCode/HorizonEngine/.claude/worktrees/claude-landscape-one-system
name=$1; shift
for kv in "$@"; do export "$kv"; done
python3 - <<E
import json
json.dump({"CustomConfig": [], "KnownProjects": ["$B/tiles/HEProject.heproj"], "LastProjectPath": "$B/tiles/HEProject.heproj", "RHI": 1 if False else json.load(open("$B/rhi.json"))}, open("$B/cfg/config.json", "w"))
E
rm -f $B/raw/$name.bmp
cd $W/out/deploy/Editor
HE_CONFIG_DIR=$B/cfg HE_SKIP_PROJECT_PREFLIGHT=1 HE_COLLAB_OFFLINE=1 HE_HIDDEN_WINDOW=1 HE_DUMP_RHI=Metal \
HE_DUMP_PATH=$B/raw/$name.bmp HE_DUMP_QUIT=1 HE_DUMP_TILEWORLD=/private/tmp/claude-501/s/609854732470/scratchpad/bed/hills.hlp,2 HE_DUMP_TILEWORLDGEN=40,3000,1200 HE_DUMP_SKYTEST=1 HE_SKY_TIME=30 \
HE_DUMP_TOD=${TOD:-0.5} HE_DUMP_COVERAGE=0 HE_DUMP_CLOUDMODE=0 HE_DUMP_FRAMES=${FRAMES:-120} \
./HorizonEditor > $B/raw/$name.log 2>&1
sips -s format png $B/raw/$name.bmp --out $B/raw/$name.png >/dev/null 2>&1 && echo ok $name || echo FAILED $name
