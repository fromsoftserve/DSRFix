import sys, glob, os
sys.stdout.reconfigure(encoding='utf-8')
std = set("""Master Lower_Root Pelvis L_Thigh L_Calf L_Foot L_Toe0 LCalfTwist L_Wepon_Case R_Thigh R_Calf R_Foot R_Toe0 RCalfTwist R_Wepon_Case Upper_Root Spine Spine1 B_Wepon_Case B_Wepon_Case0_L B_Wepon_Case0_R L_Clavicle L_UpperArm L_Forearm L_Hand L_Finger0 L_Finger01 L_Finger02 L_Finger1 L_Finger11 L_Finger12 L_Finger2 L_Finger21 L_Finger22 L_Shield L_Weapon L_ForeTwist L_Shoulderpad LUpArmTwist L_Po Neck Head R_Clavicle R_UpperArm R_Forearm R_Hand R_Finger0 R_Finger01 R_Finger02 R_Finger1 R_Finger11 R_Finger12 R_Finger2 R_Finger21 R_Finger22 R_Shield R_Weapon R_ForeTwist R_Shoulderpad RUpArmTwist R_Po L_Toe0Nub R_Toe0Nub HeadNub L_Finger0Nub L_Finger1Nub L_Finger2Nub R_Finger0Nub R_Finger1Nub R_Finger2Nub Model_Dmy""".split())
S_ = "C:/Users/fromsoftserve/AppData/Local/Temp/claude/988e8d21d6a8ec6e/850529ea-c982-48d8-b6f2-fa10f5bbf5f6/scratchpad/A/"
n = 0
for line in open(S_ + "bone_hits_parts.txt", encoding="utf-8"):
    p = line.rstrip("\n").split("\t")
    if p[0] not in std:
        n += 1
        print(f"{p[0]}\t{p[1]}\t{p[2][:110]}")
print("count", n)
