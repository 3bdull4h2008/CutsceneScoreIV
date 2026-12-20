import os, re, wave, json

GTA_DIR = r"C:\Program Files (x86)\Steam\steamapps\common\Grand Theft Auto IV\GTAIV"
INI_PATH = os.path.join(GTA_DIR, "plugins", "CutsceneScoreIV.ini")
PLUGINS_DIR = os.path.join(GTA_DIR, "plugins")
TRANS_PATH = r"C:\Users\abdullah\.gemini\antigravity\scratch\CutsceneScoreIV\inmission_transcripts.json"

with open(TRANS_PATH, "r", encoding="utf-8") as f:
    trans = json.load(f)
trans_lower = {k.lower(): v for k, v in trans.items()}

def wav_dur_ms(rel_path):
    p = os.path.join(PLUGINS_DIR, rel_path)
    if not os.path.exists(p): return 0
    with wave.open(p, "rb") as wf:
        return int(1000.0 * wf.getnframes() / wf.getframerate())

cues = []
cur = None
with open(INI_PATH, "r", encoding="utf-8") as f:
    for line in f:
        line = line.split(";", 1)[0].strip()
        if not line: continue
        if line.startswith("[") and line.endswith("]"):
            if cur: cues.append(cur)
            cur = {"section": line[1:-1]}
        elif "=" in line and cur is not None:
            k, v = [x.strip() for x in line.split("=", 1)]
            cur[k.lower()] = v
if cur: cues.append(cur)

print(f"{'SECTION':28s} {'CS':8s} {'TRK_DUR':>8s} {'NEED_MS':>8s} {'LOOP':>4s} {'LINGER':>7s} {'STATUS'}")
print("-" * 90)
for c in cues:
    if c["section"] in ("SETTINGS", "CUE_SKIP_INTRO", "CUE_COMEDY_CLUB"):
        continue
    cs = c.get("cutscenename", "").lower()
    trk = c.get("track", "")
    tdur = wav_dur_ms(trk)
    in_ms = int(c.get("inpointms", c.get("delayms", "0")))
    out_ms = int(c.get("outpointms", "0"))
    linger = int(c.get("lingerafterendms", "0"))
    loop = c.get("loop", "0")
    cs_dur = int(trans_lower[cs]["duration_s"] * 1000) if cs in trans_lower else 0
    if out_ms > in_ms:
        need = out_ms - in_ms
    elif cs_dur > 0:
        need = max(0, cs_dur - in_ms) + linger
    else:
        need = linger
    status = "OK"
    if loop == "0" and tdur > 0 and need > tdur:
        status = f"CUTS EARLY BY {(need - tdur)/1000:.1f}s!!"
    elif loop == "0" and cs_dur == 0:
        status = f"cs_dur_unknown (trk={tdur/1000:.1f}s)"
    print(f"{c['section']:28s} {cs:8s} {tdur/1000:7.1f}s {need/1000:7.1f}s {loop:>4s} {linger/1000:6.1f}s  {status}")
