from __future__ import annotations

from dataclasses import dataclass

from soulstruct.havok.enums import *
from ..core import *


from .hkpConstraintData import hkpConstraintData
from .hkpStiffSpringConstraintDataAtoms import hkpStiffSpringConstraintDataAtoms


@dataclass(slots=True, eq=False, repr=False, kw_only=True)
class hkpStiffSpringConstraintData(hkpConstraintData):
    alignment = 16
    byte_size = 128
    tag_type_flags = TagDataType.Class

    __tag_format_flags = 41
    __hsh = 2555846022

    local_members = (
        Member(32, "atoms", hkpStiffSpringConstraintDataAtoms),
    )
    members = hkpConstraintData.members + local_members

    atoms: hkpStiffSpringConstraintDataAtoms
