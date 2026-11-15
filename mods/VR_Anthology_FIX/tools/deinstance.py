"""Convert Anthology 2.1 hardware-instanced detail shaders back to the
constant-array path used by the stock / VR engine.
usage: deinstance.py <mods_dir> <out_r3_dir>"""
import glob, os, re, sys

mods, out = sys.argv[1], sys.argv[2]
src_dir = glob.glob(os.path.join(mods, "[[]GFX[]] ScreenSpaceShaders Update 23.5*", "gamedata", "shaders", "r3"))[0]
os.makedirs(out, exist_ok=True)

SIG = re.compile(r"main\s*\(\s*v_detail v,\s*float4 m0 : TEXCOORD1, float4 m1 : TEXCOORD2, float4 m2 : TEXCOORD3,\s*"
                 r"float4 inst_na : TEXCOORD4, float4 inst_sh : TEXCOORD5\)\s*\{\s*(v2p_\w+)\s+O;", re.S)
PROLOGUE = """main (v_detail v)
{
	\\1 O;

	// VR engine: per-instance data comes from the constant arrays, not an instance stream
	int i = v.misc.w;
	float4 m0 = array[i+0];
	float4 m1 = array[i+1];
	float4 m2 = array[i+2];
	float4 c0 = array[i+3];          // (sun, sun, sun, hemi)
	float4 inst_na = exdata[i / 4];  // terrain normal xyz + alpha w
	float4 inst_sh = float4(c0.x, c0.w, 0, 0);
"""
DECLS = "\nfloat4 array[61*4];\nfloat4 exdata[61];\n"
FADE = re.compile(r"(uniform\s+)?float4\s+dt_fade_params\s*;")

for name in ("deffer_grass.vs", "deffer_detail_s_flat.vs", "deffer_detail_w_flat.vs"):
    text = open(os.path.join(src_dir, name), encoding="utf-8", errors="surrogateescape").read()
    text, n = SIG.subn(PROLOGUE, text)
    assert n == 1, (name, "signature")
    # The engine applies the distance fade on the CPU, so turn the shader-side fade off.
    text, n = FADE.subn("static const float4 dt_fade_params = float4(0, 0, 0, 0);" + DECLS, text)
    assert n == 1, (name, "fade")
    assert "array[" in text and "TEXCOORD1" not in text
    with open(os.path.join(out, name), "w", encoding="utf-8", errors="surrogateescape", newline="") as f:
        f.write(text)
    print("wrote", name)
