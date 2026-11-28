from soulstruct.darksouls1r.params.gameparambnd import GameParamBND
G = "D:/SteamLibrary/steamapps/common/DARK SOULS REMASTERED"
gp = GameParamBND.from_path(G + "/param/GameParam/GameParam.parambnd.dcx")
A = gp.Armor
rows = {k: A[k] for k in A.keys()} if hasattr(A,'keys') else {}
print("keys sample", list(A.keys())[:3], "...", "530000" , 530000 in list(A.keys()))
F = ['EquipmentModel','EquipmentModelGender','EquipmentModelCategory','ArmorType','EquippedToHead','EquippedToBody','EquippedToHands','EquippedToLegs','ArmorUpgradeID','FemaleIcon']
for rid in [530000,531000,532000,533000,530005,531005,532005,533005]:
    try:
        r = A[rid]
    except Exception as ex:
        print(rid, "ERR", ex); continue
    print(rid, {f: getattr(r,f,None) for f in F})
# also show any Armor row whose EquipmentModel is in the 3x range and see sets
