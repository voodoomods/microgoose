# event_wake with time slicing off (abandoned)

Built from b5ba07f (the first fix, d71528e's port) with one change in
`ports/stm32h7/include/FreeRTOSConfig.h`:

    #define configUSE_TIME_SLICING                  0

The aim was to remove the 1 ms time slices, to see which late wakes were
left without them. The idle sweeps ran and found no late wakes. The busy
sweeps never printed: the console stopped after the idle ones until the
240 s ran out. The spinner never blocks, and without time slicing nothing
gives a task of the same priority the CPU back once the waiting task, after
lowering its priority, has yielded to the spinner. So this build can't run
the busy cases, and the trace (`*-event-wake-trace`) was used instead.
