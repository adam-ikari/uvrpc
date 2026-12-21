/**
 * Transport lifetime / teardown ordering test.
 *
 * Verifies that freeing a server transport BEFORE its connected client
 * transport does not use-after-free or double-free (a regression that
 * previously existed in INPROC and SAMELOOP). Exercises both transports on
 * both the same-loop transports. Run under ASAN for full effect.
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <uv.h>
#include "../../include/uvrpc.h"
#include "../../include/uvbus.h"
#include "../free_port.h"

static int got=0;
static void s_recv(const uint8_t* d, size_t s, void* c, void* sx){(void)d;(void)s;(void)c;(void)sx;got++;}
static void c_recv(const uint8_t* d, size_t s, void* c, void* sx){(void)d;(void)s;(void)c;(void)sx;got++;}

/* Same ordering on a transport with handles: free the server first, then the
 * client, and require the loop to close cleanly. */
static int socket_server_freed_first(const char* label,const char* address,
                                     uvbus_transport_type_t type){
    uv_loop_t loop={0};
    uv_loop_init(&loop);

    uvbus_config_t* sc=uvbus_config_new();
    uvbus_config_set_loop(sc,&loop);
    uvbus_config_set_address(sc,address);
    uvbus_config_set_transport(sc,type);
    uvbus_config_set_recv_callback(sc,s_recv,NULL);
    uvbus_t* sb=uvbus_server_new(sc);

    uvbus_config_t* cc=uvbus_config_new();
    uvbus_config_set_loop(cc,&loop);
    uvbus_config_set_address(cc,address);
    uvbus_config_set_transport(cc,type);
    uvbus_config_set_recv_callback(cc,c_recv,NULL);
    uvbus_t* cb=uvbus_client_new(cc);

    int rc=0;
    if(!sb||!cb){printf("%s creation failed\n",label);rc=1;goto out;}
    if(uvbus_listen(sb)!=UVBUS_OK){printf("%s listen failed\n",label);rc=1;goto out;}
    if(uvbus_connect(cb)!=UVBUS_OK){printf("%s connect failed\n",label);rc=1;goto out;}
    /* Socket connects complete on the loop, unlike the in-process ones. */
    for(int i=0;i<20;i++) uv_run(&loop,UV_RUN_NOWAIT);

    uvbus_free(sb);
    sb=NULL;
    uvbus_free(cb);
    cb=NULL;
    for(int i=0;i<100;i++){ if(uv_run(&loop,UV_RUN_NOWAIT)==0) break; }
    if(uv_loop_close(&loop)!=0){printf("%s loop did not close\n",label);rc=1;}
    else printf("%s server-freed-first: OK\n",label);
out:
    if(sb) uvbus_free(sb);
    if(cb) uvbus_free(cb);
    uvbus_config_free(sc);
    uvbus_config_free(cc);
    return rc;
}

int main(void){
    uv_loop_t loop={0};
    uv_loop_init(&loop);

    /* INPROC server + client. The registry is how the two find each other.
     * listen/connect results are checked below: this test is about a
     * use-after-free on a *live* endpoint, and it would pass just as happily
     * if the endpoints never came up at all. */
    uvbus_loop_registry_t* reg=uvbus_loop_registry_new();
    if(!reg){printf("registry creation failed\n");return 1;}

    uvbus_config_t* sc=uvbus_config_new();
    uvbus_config_set_loop(sc,&loop);
    uvbus_config_set_loop_registry(sc,reg);
    uvbus_config_set_address(sc,"inproc://uaf");
    uvbus_config_set_transport(sc,UVBUS_TRANSPORT_INPROC);
    uvbus_config_set_recv_callback(sc,s_recv,NULL);
    uvbus_t* sb=uvbus_server_new(sc);

    uvbus_config_t* cc=uvbus_config_new();
    uvbus_config_set_loop(cc,&loop);
    uvbus_config_set_loop_registry(cc,reg);
    uvbus_config_set_address(cc,"inproc://uaf");
    uvbus_config_set_transport(cc,UVBUS_TRANSPORT_INPROC);
    uvbus_config_set_recv_callback(cc,c_recv,NULL);
    uvbus_t* cb=uvbus_client_new(cc);

    if(uvbus_listen(sb)!=UVBUS_OK){printf("INPROC listen failed\n");return 1;}
    if(uvbus_connect(cb)!=UVBUS_OK){printf("INPROC connect failed\n");return 1;}
    /* free server FIRST, then client (the UAF ordering) */
    uvbus_free(sb);
    uvbus_free(cb);
    uvbus_config_free(sc);
    uvbus_config_free(cc);
    uvbus_loop_registry_free(reg);
    /* run loop to process any pending close callbacks */
    for(int i=0;i<10;i++) uv_run(&loop,UV_RUN_NOWAIT);
    if(uv_loop_close(&loop)!=0){printf("INPROC loop did not close\n");return 1;}
    printf("INPROC server-freed-first: OK (no crash/double-free)\n");

    /* SAMELOOP same test */
    uv_loop_t loop2={0};
    uv_loop_init(&loop2);
    uvbus_loop_registry_t* reg2=uvbus_loop_registry_new();
    if(!reg2){printf("registry creation failed\n");return 1;}
    uvbus_config_t* s2=uvbus_config_new();
    uvbus_config_set_loop(s2,&loop2);
    uvbus_config_set_loop_registry(s2,reg2);
    uvbus_config_set_address(s2,"sameloop://uaf");
    uvbus_config_set_transport(s2,UVBUS_TRANSPORT_SAMELOOP);
    uvbus_config_set_recv_callback(s2,s_recv,NULL);
    uvbus_t* sb2=uvbus_server_new(s2);
    uvbus_config_t* c2=uvbus_config_new();
    uvbus_config_set_loop(c2,&loop2);
    uvbus_config_set_loop_registry(c2,reg2);
    uvbus_config_set_address(c2,"sameloop://uaf");
    uvbus_config_set_transport(c2,UVBUS_TRANSPORT_SAMELOOP);
    uvbus_config_set_recv_callback(c2,c_recv,NULL);
    uvbus_t* cb2=uvbus_client_new(c2);
    if(uvbus_listen(sb2)!=UVBUS_OK){printf("SAMELOOP listen failed\n");return 1;}
    if(uvbus_connect(cb2)!=UVBUS_OK){printf("SAMELOOP connect failed\n");return 1;}
    uvbus_free(sb2);   /* server first */
    uvbus_free(cb2);   /* then client */
    uvbus_config_free(s2);
    uvbus_config_free(c2);
    uvbus_loop_registry_free(reg2);
    for(int i=0;i<10;i++) uv_run(&loop2,UV_RUN_NOWAIT);
    if(uv_loop_close(&loop2)!=0){printf("SAMELOOP loop did not close\n");return 1;}
    printf("SAMELOOP server-freed-first: OK (no crash/double-free)\n");

    /* The socket transports own real libuv handles, so the same ordering is
     * more dangerous there and the loop close is the observable: a leaked or
     * double-closed handle makes uv_loop_close fail. */
    char tcp_address[64];
    int port=acceptance_free_port();
    if(port<=0){printf("no free port\n");return 1;}
    snprintf(tcp_address,sizeof(tcp_address),"tcp://127.0.0.1:%d",port);
    if(socket_server_freed_first("TCP",tcp_address,UVBUS_TRANSPORT_TCP)!=0)return 1;

    char ipc_address[64];
    snprintf(ipc_address,sizeof(ipc_address),"ipc:///tmp/uvrpc_lifetime_%d.sock",(int)getpid());
    unlink(ipc_address+6);
    if(socket_server_freed_first("IPC",ipc_address,UVBUS_TRANSPORT_IPC)!=0)return 1;
    unlink(ipc_address+6);
    return 0;
}
