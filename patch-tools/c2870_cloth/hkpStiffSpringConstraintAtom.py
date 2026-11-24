from __future__ import annotations

from dataclasses import dataclass

from soulstruct.havok.enums import *
from ..core import *


from .hkpConstraintAtom import hkpConstraintAtom


@dataclass(slots=True, eq=False, repr=False, kw_only=True)
class hkpStiffSpringConstraintAtom(hkpConstraintAtom):
    alignment = 16
    byte_size = 32
    tag_type_flags = TagDataType.Class

    __tag_format_flags = 45
    __version = 2

    local_members = (
        Member(16, "length", hkReal),
        Member(20, "maxLength", hkReal),
        Member(24, "springConstant", hkReal),
        Member(28, "springDamping", hkReal),
    )
    members = hkpConstraintAtom.members + local_members

    length: float
    maxLength: float
    springConstant: float
    springDamping: float
