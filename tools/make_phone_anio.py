"""Write the 1st-person data slate equip annotation that loads the phone's own AnimObject.

The vanilla Equip_DataSlate.afx (1st person, player only) loads AnimObjectDataSlate, the AnimObject NPCs use too.
The copy written here loads AnimObjectStarPhone, defined in defaults/plugin/StarPhoneProMax.esm (light plugin,
a copy of ANIO 0005AFB8 with the phone model), so NPCs never get the phone.

usage: py -I tools/make_phone_anio.py <vanilla equip_dataslate.afx extracted from "Starfield - Animations.ba2"> <Data folder>
       writes <Data>/Meshes/Actors/Human/_1stPerson/Animations/Common/Equip_DataSlate.afx
"""
import os
import sys

OLD = b"<payload>AnimObjectDataSlate</payload>"
NEW = b"<payload>AnimObjectStarPhone</payload>"

src, data = sys.argv[1], sys.argv[2]
text = open(src, "rb").read()
n = text.count(OLD)
if n != 2:  # AnimObjLoad and AnimObjDraw
    sys.exit(f"expected 2 payloads, found {n}")
out = os.path.join(data, "Meshes", "Actors", "Human", "_1stPerson", "Animations", "Common", "Equip_DataSlate.afx")
os.makedirs(os.path.dirname(out), exist_ok=True)
open(out, "wb").write(text.replace(OLD, NEW))
print(f"wrote {out}")
