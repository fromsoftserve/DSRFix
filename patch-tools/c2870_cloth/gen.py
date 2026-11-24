import sys
from soulstruct.havok import enums
from soulstruct.havok.exceptions import TypeNotDefinedError
orig = enums.HavokModule.get_type
def gt(self, n):
    try: return orig(self, n)
    except TypeNotDefinedError as e: raise AttributeError(str(e))
enums.HavokModule.get_type = gt
from soulstruct.havok.core import HKX
HKX.from_path(sys.argv[1])
