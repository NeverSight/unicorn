"""PowerPC classes and structures.
"""
# Original PowerPC register subclass, NeverD contributors, 2026-12-23.

from typing import Type

# traditional unicorn imports
from unicorn import ppc_const as const

# newly introduced unicorn imports
from ..unicorn import Uc
from .types import UcReg128


class UcPPC(Uc):
    """Unicorn subclass for the PowerPC architecture.
    """

    REG_RANGE_V = range(const.UC_PPC_REG_V0, const.UC_PPC_REG_V31 + 1)
    REG_RANGE_VS = range(const.UC_PPC_REG_VS0, const.UC_PPC_REG_VS31 + 1)

    @classmethod
    def _select_reg_class(cls, reg_id: int) -> Type:
        """Select the appropriate class for the specified architectural register.
        """

        reg_class = (
            (UcPPC.REG_RANGE_V,  UcReg128),
            (UcPPC.REG_RANGE_VS, UcReg128)
        )

        return next((c for rng, c in reg_class if reg_id in rng), cls._DEFAULT_REGTYPE)


__all__ = ['UcPPC']
