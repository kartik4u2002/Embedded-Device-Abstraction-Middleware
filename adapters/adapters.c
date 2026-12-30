#include "adapters.h"
#include "iio/iio_adapter.h"
#include "tty/tty_adapter.h"
#include "v4l2/v4l2_adapter.h"
#include "virtual_device/virtual_device_adapter.h"

static edm_err_t register_one(const edm_device_adapter_t *desc)
{
    edm_err_t err = edm_abstraction_register_adapter(desc);
    return (err == EDM_ERR_ALREADY_EXISTS) ? EDM_OK : err;
}

edm_err_t edm_adapters_register_all(void)
{
    edm_err_t err;

    err = register_one(edm_iio_adapter_descriptor());
    if (err != EDM_OK) return err;

    err = register_one(edm_v4l2_adapter_descriptor());
    if (err != EDM_OK) return err;

    err = register_one(edm_tty_adapter_descriptor());
    if (err != EDM_OK) return err;

    err = register_one(edm_virtual_device_adapter_descriptor());
    if (err != EDM_OK) return err;

    return EDM_OK;
}
