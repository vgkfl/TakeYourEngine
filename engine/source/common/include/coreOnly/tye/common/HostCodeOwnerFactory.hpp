#ifndef TYE_COMMON_HOST_CODE_OWNER_FACTORY_HPP
#define TYE_COMMON_HOST_CODE_OWNER_FACTORY_HPP
#include <common/include/coreOnly/tye/common/BudgetLedger.hpp>
namespace tye {
// Trusted resident Host allocates/destroys the outer owner. Destroy original
// storage and its control block before code. The factory must not reenter the
// caller or retain an original weak control block. Never module input.
struct HostCodeOwnerFactory {
    std::size_t StorageBytes;
    std::shared_ptr<void> (*Create)(std::shared_ptr<void> storage,
        std::shared_ptr<const void> implementationCode, BudgetReservation budget);
};
}
#endif
