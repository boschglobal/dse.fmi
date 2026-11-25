// Copyright 2025 Robert Bosch GmbH
//
// SPDX-License-Identifier: Apache-2.0

#include <assert.h>
#include <dse/fmu/fmu.h>
#include <dse/fmimodelc/fmimodelc.h>


#define UNUSED(x) ((void)x)


/**
fmu_signals_reset
=================

> Required by FMU.

Parameters
----------
fmu (FmuInstanceData*)
: The FMU Descriptor object representing an instance of the FMU Model.
*/
void fmu_signals_reset(FmuInstanceData* fmu)
{
    assert(fmu);

    if (fmu->variables.signals_reset) return;
    fmu->variables.signals_reset = true;

    RuntimeModelDesc* m = fmu->data;
    assert(m);
    ModelInstanceSpec* vm =
        modelc_get_model_instance(m->model.sim, FMIMODELC_VIRTUAL_MODEL_NAME);
    if (vm && vm->model_desc) {
        for (SignalVector* sv = vm->model_desc->sv; sv && sv->name; sv++) {
            if (sv->is_binary == false) continue;
            for (uint32_t i = 0; i < sv->count; i++) {
                signal_reset(sv, i);
            }
        }
    }
}


/**
fmu_signals_setup
=================

Placeholder to signal the FMU to not use the default signal allocation.

Parameters
----------
fmu (FmuInstanceData*)
: The FMU Descriptor object representing an instance of the FMU Model.
*/
void fmu_signals_setup(FmuInstanceData* fmu)
{
    UNUSED(fmu);
}


/**
fmu_signals_remove
==================

This method frees the allocated binary signal indexes.

Parameters
----------
fmu (FmuInstanceData*)
: The FMU Descriptor object representing an instance of the FMU Model.
*/
void fmu_signals_remove(FmuInstanceData* fmu)
{
    UNUSED(fmu);
}


/**
fmu_load_signal_handlers
========================

This method assigns the signal handler function to a vtable.

Parameters
----------
fmu (FmuInstanceData*)
: The FMU Descriptor object representing an instance of the FMU Model.
*/
void fmu_load_signal_handlers(FmuInstanceData* fmu)
{
    fmu->variables.vtable.reset = fmu_signals_reset;
    fmu->variables.vtable.setup = fmu_signals_setup;
    fmu->variables.vtable.remove = fmu_signals_remove;
}
