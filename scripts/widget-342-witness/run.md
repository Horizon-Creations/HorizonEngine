Witness runs of Thema 342 step 25 (Windows, NN-WS03). Paths assume the build tree `F:\hw342b`.

    export PYTHONUSERBASE='C:\Users\<you>\AppData\Roaming\Python'   # the runs redirect APPDATA, which hides Pillow
    bash shots.sh                         # all backends; or: bash shots.sh "D3D11 Vulkan"
    python editorshot.py 0|1|2|3          # designer, game vs app project; RHI OpenGL|Vulkan|D3D11|D3D12
