import sys, logging
sys.stdout.reconfigure(encoding="utf-8", errors="replace")
logging.disable(logging.WARNING)
from soulstruct.containers import Binder
G="D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED/parts/"
for n in ["HD_A_2870","HD_A_2870_M","BD_A_2870","BD_A_2870_M","AM_A_2870","LG_M_2870","LG_F_2870","LG_M_2870_M","LG_F_2870_M"]:
    b=Binder.from_path(G+n+".partsbnd.dcx")
    print(n, [(str(e.name).split("\\")[-1].split("/")[-1], len(e.get_uncompressed_data())) for e in b.entries])
