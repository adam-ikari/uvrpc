# Session and admission

A *session* is one client connection the server has admitted into its ledger.
The server's `is_running` flag decides admission, and `uvrpc_server_stop()`
only closes admission: the listener stays bound and every session already in
the ledger keeps being served.

## stop() closes the door, not the socket

Compiled from `docs/api-reference/examples/session_admission.c`, one server
and two clients on INPROC:

```c
call_once(&loop, first, "admitted");     /* 0 */

uvrpc_server_stop(server);
call_once(&loop, second, "new client");  /* refused */
call_once(&loop, first, "old client");   /* still served */

uvrpc_server_start(server);
call_once(&loop, second, "after start"); /* admitted */
```

Measured output:

```
[main] call admitted     answered=1 status=0
[main] server stopped (admission closed, listener bound)
[main] call new client   answered=1 status=-14
[main] call old client   answered=1 status=0
[main] server started again
[main] call after start  answered=1 status=0
[main] loop close=0
```

`-14` is `UVRPC_ERROR_INVALID_STATE`. A new client is answered with an error
frame, not dropped silently; when the server is full the code is
`UVRPC_ERROR_MAX_CLIENTS` instead. The refused client is *not* added to the
ledger, so it is admitted normally once admission reopens.

`uvrpc_server_start()` is idempotent while running, and after `stop()` it
reopens admission without listening a second time (the address is still bound).

## Attaching your own context

`uvrpc_context_t` is a small carrier for user data:

```c
uvrpc_context_t* ctx = uvrpc_context_new(my_state);          /* freed by you */
uvrpc_context_t* owned = uvrpc_context_new_with_cleanup(
    my_state, my_cleanup, cleanup_data);                     /* cleanup runs on free */
uvrpc_server_set_context(server, ctx);
uvrpc_client_set_context(client, ctx);
uvrpc_context_free(ctx);   /* after the server/client are done with it */
```

`uvrpc_server_get_context()` / `uvrpc_client_get_context()` read it back, and
`uvrpc_context_get_data()` returns the pointer you stored.

See also the full [API index](./index).
