/* SPDX-License-Identifier: GPL-2.0-or-later
 * Dedicated Air 5 management. WDS remains owned by ckb01-session/CLI.
 */
#include "daemon.h"
#include "modem.h"
#include <glib-unix.h>
#include <libubox/blobmsg_json.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
static AirService *service;
static json_object *read_json(const char *path) {
  return json_object_from_file(path);
}
static gboolean is_ok(json_object *o) { return air_int(o, "ok") != 0; }
void air_publish(AirService *s, const char *name, json_object *o) {
  if (!s->bus)
    return;
  struct blob_buf b = {0};
  blob_buf_init(&b, 0);
  blobmsg_add_json_from_string(
      &b, json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN));
  ubus_send_event(s->bus, name, b.head);
  blob_buf_free(&b);
}
static void job_save(AirJob *j) {
  char *dir = g_build_filename(j->service->state_dir, "ckb01-jobs", NULL);
  g_mkdir_with_parents(dir, 0700);
  char *path = g_build_filename(dir, j->id, NULL);
  g_file_set_contents(
      path, json_object_to_json_string_ext(j->state, JSON_C_TO_STRING_PLAIN),
      -1, NULL);
  g_free(path);
  g_free(dir);
}
gboolean air_job_running(AirJob *j) {
  return j && (!strcmp(air_str(j->state, "state"), "running") ||
               !strcmp(air_str(j->state, "state"), "queued"));
}
static void job_free(gpointer p) {
  AirJob *j = p;
  if (j->watch)
    g_source_remove(j->watch);
  if (j->kill_timer)
    g_source_remove(j->kill_timer);
  g_clear_object(&j->process);
  json_object_put(j->state);
  g_free(j->id);
  g_free(j);
}
AirJob *air_job_new(AirService *s, const char *action) {
  if (g_hash_table_size(s->jobs) >= 128) {
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, s->jobs);
    while (g_hash_table_iter_next(&it, &k, &v))
      if (!air_job_running(v) && v != s->cell_job && v != s->radio_job &&
          v != s->sim_job) {
        char *dir=g_build_filename(s->state_dir,"ckb01-jobs",NULL),*file=g_build_filename(dir,k,NULL);
        unlink(file);g_free(file);g_free(dir);
        g_hash_table_iter_remove(&it);
        break;
      }
  }
  AirJob *j = g_new0(AirJob, 1);
  j->service = s;
  j->id = g_uuid_string_random();
  j->state = air_ok();
  j->started = g_get_monotonic_time();
  air_text(j->state, "id", j->id);
  air_text(j->state, "action", action);
  char *boot=NULL;
  if(g_file_get_contents("/proc/sys/kernel/random/boot_id",&boot,NULL,NULL))
    air_text(j->state,"host_boot_id",g_strstrip(boot));
  g_free(boot);
  air_text(j->state, "state", "queued");
  air_text(j->state, "phase", "queued");
  air_num(j->state, "started_at", time(NULL));
  g_hash_table_insert(s->jobs, g_strdup(j->id), j);
  job_save(j);
  return j;
}
void air_job_phase(AirJob *j, const char *phase) {
  air_text(j->state, "state", "running");
  air_text(j->state, "phase", phase);
  job_save(j);
  air_publish(j->service, "ckb01.job", j->state);
}
void air_job_finish(AirJob *j, json_object *o) {
  air_text(j->state, "state",
           j->cancelled ? "cancelled"
           : is_ok(o)   ? "complete"
                        : "failed");
  air_text(j->state, "phase", air_str(j->state, "state"));
  json_object_object_add(j->state, "result", o);
  air_num(j->state, "finished_at", time(NULL));
  if (j->watch) {
    g_source_remove(j->watch);
    j->watch = 0;
  }
  if (j->kill_timer) {
    g_source_remove(j->kill_timer);
    j->kill_timer = 0;
  }
  job_save(j);
  air_publish(j->service, "ckb01.job", j->state);
}
static void jobs_load(AirService *s) {
  char *path=g_build_filename(s->state_dir,"ckb01-jobs",NULL), *boot=NULL;
  GDir *dir=g_dir_open(path,0,NULL);
  if(!dir||!g_file_get_contents("/proc/sys/kernel/random/boot_id",&boot,NULL,NULL)) {
    if(dir){g_dir_close(dir);}g_free(path);g_free(boot);return;
  }
  const char *name;g_strstrip(boot);
  while((name=g_dir_read_name(dir))&&g_hash_table_size(s->jobs)<128) {
    if(!g_uuid_string_is_valid(name))continue;
    char *file=g_build_filename(path,name,NULL);json_object *state=read_json(file);g_free(file);
    if(!state)continue;
    if(strcmp(air_str(state,"id"),name)||strcmp(air_str(state,"host_boot_id"),boot)) {json_object_put(state);continue;}
    AirJob *j=g_new0(AirJob,1);j->service=s;j->id=g_strdup(name);j->state=state;
    g_hash_table_insert(s->jobs,g_strdup(name),j);
    if(air_job_running(j))air_job_finish(j,air_error("SERVICE_RESTARTED","Service restarted; inspect recovery status before another radio operation"));
    const char *a=air_str(state,"action");
    if(g_str_has_prefix(a,"radio_")&&(!s->radio_job||air_int(state,"started_at")>=air_int(s->radio_job->state,"started_at")))s->radio_job=j;
    if((!strcmp(a,"scan")||!strcmp(a,"lock")||!strcmp(a,"clear")||!strcmp(a,"recover"))&&
       (!s->cell_job||air_int(state,"started_at")>=air_int(s->cell_job->state,"started_at")))s->cell_job=j;
    if(g_str_has_prefix(a,"sim_")&&
       (!s->sim_job||air_int(state,"started_at")>=air_int(s->sim_job->state,"started_at")))s->sim_job=j;
  }
  g_dir_close(dir);g_free(path);g_free(boot);
}
static json_object *last_scan(AirService *s) {
  AirJob *latest=NULL;GHashTableIter it;gpointer value;
  g_hash_table_iter_init(&it,s->jobs);
  while(g_hash_table_iter_next(&it,NULL,&value)) {
    AirJob *j=value;json_object *r=NULL,*cells=NULL;
    if(strcmp(air_str(j->state,"action"),"scan")||air_job_running(j))continue;
    if(!json_object_object_get_ex(j->state,"result",&r)||!json_object_object_get_ex(r,"cells",&cells)||!json_object_is_type(cells,json_type_array))continue;
    if(!latest||air_int(j->state,"started_at")>air_int(latest->state,"started_at"))latest=j;
  }
  return latest?json_object_get(latest->state):NULL;
}
static json_object *job_ack(AirJob *j) {
  json_object *o = air_ok();
  air_text(o, "id", j->id);
  return o;
}
static json_object *caps(void) {return json_tokener_parse("{\"lock\":{\"lte\":true,\"nsa\":false,\"nr_sa\":true},\"scan\":{\"lte\":true,\"nr_sa\":true},\"antenna_mapping\":\"unmeasured\"}");}

static char *recovery_path(AirService *s) {
  return g_build_filename(s->config_dir,"cell-recovery.json",NULL);
}
static json_object *recovery_status(AirService *s) {
  char *path=recovery_path(s), *boot=NULL;json_object *saved=read_json(path);g_free(path);
  g_file_get_contents("/proc/sys/kernel/random/boot_id",&boot,NULL,NULL);
  gboolean same=saved&&boot&&!strcmp(g_strstrip(boot),air_str(saved,"host_boot_id"));
  json_object *r=air_ok();air_bool(r,"pending",same&&air_int(saved,"restoration_pending"));
  air_bool(r,"from_this_boot",same);if(saved)json_object_object_add(r,"journal",saved);g_free(boot);return r;
}
static char *scs_path(AirService *s) {
  return g_build_filename(s->config_dir,"scs-evidence.json",NULL);
}
static void scs_add(AirService *s,json_object *record) {
  for(size_t i=0;i<json_object_array_length(s->scs_records);i++) {
    json_object *old=json_object_array_get_idx(s->scs_records,i);
    if(!strcmp(air_str(old,"plmn"),air_str(record,"plmn"))&&!strcmp(air_str(old,"nci"),air_str(record,"nci"))&&air_int(old,"pci")==air_int(record,"pci")&&air_int(old,"arfcn")==air_int(record,"arfcn")) {
      if(air_int(old,"scs_khz")==air_int(record,"scs_khz")&&air_int(record,"observed_at")-air_int(old,"observed_at")>=0&&air_int(record,"observed_at")-air_int(old,"observed_at")<300)return;
      json_object_array_del_idx(s->scs_records,i,1);break;
    }
  }
  json_object_array_add(s->scs_records,json_object_get(record));
  if(json_object_array_length(s->scs_records)>64)json_object_array_del_idx(s->scs_records,0,1);
  char *path=scs_path(s);g_file_set_contents(path,json_object_to_json_string(s->scs_records),-1,NULL);g_free(path);
}
static gboolean scs_allowed(AirService *s,json_object *args,json_object **selected) {
  json_object *serv=NULL;json_object_object_get_ex(s->cell,"serving",&serv);
  unsigned band=air_int(args,"band");if(!band)band=air_int(serv,"band");
  json_object *scan=last_scan(s),*result=NULL,*cells=NULL;
  json_object_object_get_ex(scan,"result",&result);json_object_object_get_ex(result,"cells",&cells);
  for(size_t i=0;i<json_object_array_length(s->scs_records);i++) {
    json_object *r=json_object_array_get_idx(s->scs_records,i);
    if(band!=(air_int(r,"band")?air_int(r,"band"):air_int(serv,"band")))continue;
    if(air_int(r,"pci")!=air_int(args,"pci")||air_int(r,"arfcn")!=air_int(args,"arfcn")||air_int(r,"scs_khz")!=air_int(args,"scs"))continue;
    if(air_int(serv,"ok")&&air_scs_matches(r,serv,time(NULL))){*selected=json_object_get(r);if(scan)json_object_put(scan);return TRUE;}
    if(time(NULL)-air_int(scan,"finished_at")<0||time(NULL)-air_int(scan,"finished_at")>1800)continue;
    for(size_t j=0;j<json_object_array_length(cells);j++) {
      json_object *c=json_object_array_get_idx(cells,j),*ncis=NULL,*plmns=NULL;
      if(air_int(c,"pci")!=air_int(r,"pci")||air_int(c,"arfcn")!=air_int(r,"arfcn")||strcmp(air_str(serv,"plmn"),air_str(r,"plmn")))continue;
      json_object_object_get_ex(c,"ncis",&ncis);json_object_object_get_ex(c,"plmns",&plmns);
      gboolean nci=FALSE,plmn=FALSE;
      for(size_t k=0;k<json_object_array_length(ncis);k++)if(!strcmp(json_object_get_string(json_object_array_get_idx(ncis,k)),air_str(r,"nci")))nci=TRUE;
      for(size_t k=0;k<json_object_array_length(plmns);k++)if(!strcmp(json_object_get_string(json_object_array_get_idx(plmns,k)),air_str(r,"plmn")))plmn=TRUE;
      if(nci&&plmn&&air_scs_matches(r,r,time(NULL))){*selected=json_object_get(r);json_object_put(scan);return TRUE;}
    }
  }
  if(scan){json_object_put(scan);}return FALSE;
}
static json_object *snapshot(AirService *s) {
  json_object *o = json_tokener_parse(json_object_to_json_string(s->cache));
  air_bool(o, "ok", TRUE);
  air_num(o, "api_version", 1);
  air_bool(o, "control_ready", s->control_ready);
  air_text(o, "iccid", s->iccid);
  json_object_object_add(o, "capabilities", caps());
  json_object_object_add(o, "cell", json_object_get(s->cell));
  char *p = g_build_filename(s->state_dir, "ckb01-cellular-session.json", NULL);
  json_object *data = read_json(p);
  g_free(p);
  json_object_object_add(o, "data_session", data);
  air_num(o, "server_time", time(NULL));
  air_text(o, "data_owner", "ckb01-session");
  json_object_object_add(o, "recovery", recovery_status(s));
  return o;
}
static gboolean child_kill(gpointer data) {
  AirJob *j = data;
  j->kill_timer = 0;
  if (air_job_running(j) && j->process) {
    g_subprocess_force_exit(j->process);
    air_bool(j->state, "forced_exit", TRUE);
  }
  return G_SOURCE_REMOVE;
}
static void child_term(AirJob *j) {
  if (!j || !j->process || !air_job_running(j) || j->cancelled)
    return;
  j->cancelled = TRUE;
  air_job_phase(j, "cancelling_and_restoring");
  g_subprocess_send_signal(j->process, SIGTERM);
  j->kill_timer = g_timeout_add_seconds(70, child_kill, j);
}
static void cell_done(GObject *obj, GAsyncResult *res, gpointer data) {
  AirJob *j = data;
  char *out = NULL, *error = NULL;
  GError *e = NULL;
  gboolean read = g_subprocess_communicate_utf8_finish(G_SUBPROCESS(obj), res,
                                                       &out, &error, &e);
  json_object *o =
      read && out && strlen(out) < 1048576 ? json_tokener_parse(out) : NULL;
  if (!o)
    o = air_error("CELL_WORKER", e ? e->message
                                 : error && *error
                                     ? error
                                     : "Cell worker returned no JSON");
  if (!g_subprocess_get_successful(G_SUBPROCESS(obj)))
    air_bool(o, "ok", FALSE);
  if (air_int(o, "restoration_pending"))
    air_text(j->state, "recovery", "needs_recovery");
  json_object *proof=air_scs_proof(o);if(air_int(proof,"ok"))scs_add(j->service,proof);json_object_put(proof);
  if(g_str_has_prefix(air_str(j->state,"action"),"radio_")){
    json_object *record=NULL,*config=NULL,*nas=NULL,*serving=NULL;
    json_object_object_get_ex(o,is_ok(o)?"candidate":"before",&record);
    if(record){json_object_object_get_ex(record,"config",&config);json_object_object_get_ex(record,"nas",&nas);if(config)json_object_object_add(j->service->radio,"config",json_object_get(config));if(nas)json_object_object_add(j->service->radio,"raw",json_object_get(nas));}
    json_object_object_get_ex(o,"serving",&serving);if(serving)json_object_object_add(j->service->radio,"serving",json_object_get(serving));
    air_num(j->service->radio,"observed_at",time(NULL));
    char *p=g_strdup_printf("%s/ckb01-radio-%s.json",j->service->state_dir,j->id);unlink(p);g_free(p);}
  air_job_finish(j, o);
  if (g_str_has_prefix(air_str(j->state, "action"), "sim_"))
    air_sim_refresh(j->service);
  g_clear_object(&j->process);
  g_clear_error(&e);
  g_free(out);
  g_free(error);
}
static char *radio_file(AirService *s,const char *name) {
 (void)s;const char *dir=g_getenv("CKB01_RADIO_DIR");return g_build_filename(dir?dir:"/etc/ckb01-modem",name,NULL);
}
static void radio_read_done(GObject *obj,GAsyncResult *res,gpointer data) {
 AirService *s=data;char *out=NULL,*err=NULL;GError *e=NULL;
 if(g_subprocess_communicate_utf8_finish(G_SUBPROCESS(obj),res,&out,&err,&e)&&out&&strlen(out)<1048576) {
  json_object *o=json_tokener_parse(out);if(o){json_object_put(s->radio);s->radio=o;air_num(o,"observed_at",time(NULL));}
 }
 s->radio_poll=FALSE;g_object_unref(obj);g_clear_error(&e);g_free(out);g_free(err);
}
static void poll_radio(AirService *s) {
 if(!s->control_ready||s->radio_poll||air_job_running(s->radio_job)||air_job_running(s->cell_job))return;
 GError *e=NULL;GSubprocessLauncher *l=g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE|G_SUBPROCESS_FLAGS_STDERR_PIPE);const char *dir=g_getenv("CKB01_RADIO_DIR");g_subprocess_launcher_setenv(l,"CKB01_RADIO_DIR",dir?dir:"/etc/ckb01-modem",TRUE);
 const char *argv[]={s->cli_path,"radio-policy","status",NULL};GSubprocess *p=g_subprocess_launcher_spawnv(l,argv,&e);g_object_unref(l);
 if(p){s->radio_poll=TRUE;g_subprocess_communicate_utf8_async(p,NULL,NULL,radio_read_done,s);}g_clear_error(&e);
}
static gboolean radio_watch(gpointer data) {
 AirJob *j=data;char *file=radio_file(j->service,"radio-transaction.json");json_object *o=read_json(file);g_free(file);
 if(o){const char *pid=j->process?g_subprocess_get_identifier(j->process):NULL;if(pid&&air_int(o,"pid")==g_ascii_strtoll(pid,NULL,10)){json_object *steps=NULL;json_object_object_get_ex(o,"steps",&steps);if(steps)json_object_object_add(j->state,"steps",json_object_get(steps));if(!j->cancelled&&*air_str(o,"phase"))air_job_phase(j,air_str(o,"phase"));}json_object_put(o);}
 if(g_get_monotonic_time()-j->started>240*G_USEC_PER_SEC){child_term(j);}return G_SOURCE_CONTINUE;
}
static json_object *radio_start(AirService *s,const char *method,json_object *args) {
 if(!s->control_ready)return air_error("TRANSPORT_OFFLINE","Control transport is not ready");
 if(air_job_running(s->radio_job)||air_job_running(s->cell_job))return air_error("BUSY","Another modem operation is running");
 char action[40];g_snprintf(action,sizeof(action),"radio_%s",method);AirJob *j=air_job_new(s,action);s->radio_job=j;
 char *request=g_strdup_printf("%s/ckb01-radio-%s.json",s->state_dir,j->id);GError *e=NULL;
 if(!g_file_set_contents(request,json_object_to_json_string(args),-1,&e)){air_job_finish(j,air_error("PERSIST_FAILED",e?e->message:"Cannot save request"));g_clear_error(&e);g_free(request);return job_ack(j);}
 GSubprocessLauncher *l=g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE|G_SUBPROCESS_FLAGS_STDERR_PIPE);const char *dir=g_getenv("CKB01_RADIO_DIR");g_subprocess_launcher_setenv(l,"CKB01_RADIO_DIR",dir?dir:"/etc/ckb01-modem",TRUE);
 const char *argv[]={s->cli_path,"radio-policy",method,request,NULL};
 if(!strcmp(method,"restore")){char *file=radio_file(s,"radio-transaction.json");json_object *t=read_json(file);g_free(file);if(air_int(t,"pending")){argv[2]="recover";argv[3]=NULL;}if(t)json_object_put(t);}
 j->process=g_subprocess_launcher_spawnv(l,argv,&e);g_object_unref(l);g_free(request);
 if(!j->process){air_job_finish(j,air_error("RADIO_WORKER",e?e->message:"Cannot start worker"));g_clear_error(&e);return job_ack(j);}
 air_job_phase(j,"starting");j->watch=g_timeout_add_seconds(1,radio_watch,j);g_subprocess_communicate_utf8_async(j->process,NULL,NULL,cell_done,j);return job_ack(j);
}
static gboolean cell_watch(gpointer data) {
  AirJob *j = data;
  if (!air_job_running(j)) {
    j->watch = 0;
    return G_SOURCE_REMOVE;
  }
  json_object *p = read_json("/tmp/ckb01-cell-last.json");
  if (p && air_int(p, "monotonic_ms") >= j->started / 1000) {
    if (!j->cancelled && strlen(air_str(p, "phase")))
      air_text(j->state, "phase", air_str(p, "phase"));
    json_object_object_add(j->state, "progress", p);
    job_save(j);
    if (air_int(p, "restoration_pending")) {
      char *path = g_build_filename(j->service->config_dir, "cell-recovery.json", NULL);
      g_file_set_contents(path, json_object_to_json_string(p), -1, NULL);
      g_free(path);
    }
  } else if (p)
    json_object_put(p);
  if (g_get_monotonic_time() - j->started > 220 * G_USEC_PER_SEC)
    child_term(j);
  return G_SOURCE_CONTINUE;
}
static json_object *cell_start(AirService *s, json_object *args) {
  const char *action = air_str(args, "action"), *rat = air_str(args, "rat");
  if (strcmp(action, "scan") && strcmp(action, "lock") &&
      strcmp(action, "clear") && strcmp(action,"recover"))
    return air_error("INVALID_ACTION", "Unknown cell action");
  json_object *serv=NULL;json_object_object_get_ex(s->cell,"serving",&serv);
  gboolean lte=!strcmp(air_str(serv,"rat"),"lte");
  if(strcmp(action,"recover")&&*rat&&strcmp(rat,"lte")&&strcmp(rat,"nr"))return air_error("INVALID_RAT","Invalid radio technology");
  if(air_job_running(s->radio_job))return air_error("BUSY","Radio configuration is running");
  if(air_job_running(s->cell_job))return air_error("BUSY","Cell operation is running");
  if(air_job_running(s->sim_job))return air_error("BUSY","SIM operation is running");
  if(!s->control_ready)return air_error("TRANSPORT_OFFLINE","Control transport is not ready");
  if(strcmp(action,"recover")&&(*rat&&strcmp(rat,lte?"lte":"nr")))return air_error("STATE_CHANGED","Connection changed; refresh the page");
  unsigned band=air_int(args,"band");if(!band)band=air_int(serv,"band");
  if(!strcmp(action,"lock")&&(air_int(args,"pci")<0||air_int(args,"pci")>(lte?503:1007)||air_int(args,"arfcn")<0||air_int(args,"arfcn")>(lte?65535:3279165)||(!lte&&(!band||band>512||!air_int(args,"scs")))))return air_error("INVALID_TARGET","Invalid cell parameters");
  json_object *selected_scs=NULL;
  if(!lte&&!strcmp(action,"lock")&&!scs_allowed(s,args,&selected_scs))return air_error("SCS_UNCONFIRMED","SCS does not match cell observations");
  char pci[20],freq[20],scs[20],band_text[20],command[24];
  g_snprintf(pci,sizeof(pci),"%lld",(long long)air_int(args,"pci"));g_snprintf(freq,sizeof(freq),"%lld",(long long)air_int(args,"arfcn"));g_snprintf(scs,sizeof(scs),"%lld",(long long)air_int(args,"scs"));g_snprintf(band_text,sizeof(band_text),"%u",band);
  g_snprintf(command,sizeof(command),"%s%s",lte&&strcmp(action,"recover")?"lte-":"",action);
  const char *argv[]={s->cli_path,"cell",command,NULL,NULL,NULL,NULL,NULL};
  if(!strcmp(action,"lock")){argv[3]=pci;argv[4]=freq;if(!lte){argv[5]=scs;argv[6]=band_text;}}
  AirJob *j = air_job_new(s, action);
  s->cell_job = j;air_text(j->state,"rat",lte?"lte":"nr");
  char *recover_file=recovery_path(s);
  if(!strcmp(action,"recover"))argv[3]=recover_file;
  GError *e = NULL;
  GSubprocessLauncher *launcher=g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE|G_SUBPROCESS_FLAGS_STDERR_PIPE);
  g_subprocess_launcher_setenv(launcher,"CKB01_CELL_RECOVERY_FILE",recover_file,TRUE);
  if(!lte&&band)g_subprocess_launcher_setenv(launcher,"CKB01_SCAN_NR_BAND",band_text,TRUE);
  if(selected_scs){g_subprocess_launcher_setenv(launcher,"CKB01_EXPECTED_NCI",air_str(selected_scs,"nci"),TRUE);json_object_object_add(j->state,"scs_evidence",selected_scs);}
  j->process=g_subprocess_launcher_spawnv(launcher,argv,&e);
  g_object_unref(launcher);g_free(recover_file);
  if (!j->process) {
    air_job_finish(j, air_error("CELL_WORKER", e->message));
    g_clear_error(&e);
    return job_ack(j);
  }
  air_job_phase(j, "starting");
  j->watch = g_timeout_add_seconds(1, cell_watch, j);
  g_subprocess_communicate_utf8_async(j->process, NULL, NULL, cell_done, j);
  return job_ack(j);
}
static void poll_cell_done(GObject *obj, GAsyncResult *res, gpointer data) {
  AirService *s = data;
  char *out = NULL, *err = NULL;
  GError *e = NULL;
  gboolean ok = g_subprocess_communicate_utf8_finish(G_SUBPROCESS(obj), res,
                                                     &out, &err, &e);
  json_object *o =
      ok && out && strlen(out) < 262144 ? json_tokener_parse(out) : NULL;
  if (o) {
    json_object_put(s->cell);
    s->cell = o;
    air_num(o, "observed_at", time(NULL));
    json_object *serv=NULL;json_object_object_get_ex(o,"serving",&serv);
    if(air_int(serv,"ok")&&air_int(serv,"band")>0&&air_int(serv,"sa")&&air_int(serv,"scs_khz")>0) {
      json_object *sample=json_tokener_parse(json_object_to_json_string(serv));
      air_num(sample,"observed_at",time(NULL));air_num(sample,"band",air_int(serv,"band"));
      s->scs_streak=s->scs_candidate&&air_scs_matches(s->scs_candidate,sample,time(NULL))?s->scs_streak+1:1;
      if(s->scs_candidate){json_object_put(s->scs_candidate);}s->scs_candidate=sample;
      if(s->scs_streak>=3){air_text(sample,"source","NAS-0x004d-0x5d-three-serving-samples");scs_add(s,sample);}
    }else s->scs_streak=0;
  }
  s->cell_poll = FALSE;
  g_object_unref(obj);
  g_free(out);
  g_free(err);
  g_clear_error(&e);
}
static void poll_cell(AirService *s) {
  if (!s->control_ready || s->cell_poll || air_job_running(s->cell_job)||air_job_running(s->radio_job))
    return;
  GSubprocess *p = g_subprocess_new(
      G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE, NULL,
      "/usr/libexec/timeout-coreutils", "-k", "2", "12", s->cli_path, "cell",
      "status", NULL);
  if (p) {
    s->cell_poll = TRUE;
    g_subprocess_communicate_utf8_async(p, NULL, NULL, poll_cell_done, s);
  }
}
static json_object *raw_decoded(json_object *raw, const char *key,
                                json_object *(*decode)(const char *)) {
  json_object *tlvs = NULL;
  if (!raw || !json_object_object_get_ex(raw, "tlvs", &tlvs) || !tlvs)
    return NULL;
  const char *h = air_str(tlvs, key);
  if (!*h)
    return NULL;
  json_object *o = decode(h);
  if (!air_int(o, "ok")) {
    json_object_put(o);
    return NULL;
  }
  return o;
}
static json_object *sim_status(AirService *s) {
  json_object *o = air_ok(), *sim = NULL, *slots_raw = NULL;
  air_bool(o, "control_ready", s->control_ready);
  air_text(o, "mode", s->sim_mode);
  json_object_object_add(
      o, "job",
      s->sim_job ? json_object_get(s->sim_job->state)
                 : json_tokener_parse("{\"state\":\"idle\"}"));
  json_object_object_get_ex(s->cache, "sim", &sim);
  json_object_object_get_ex(s->cache, "sim_slots", &slots_raw);
  json_object *slots = raw_decoded(slots_raw, "10", sim_slot_status_decode);
  json_object *cards = raw_decoded(sim, "10", sim_card_status_decode);
  json_object_object_add(o, "slots", slots ? slots : json_object_new_array());
  json_object_object_add(o, "card", cards ? cards : json_object_new_object());
  unsigned active = 0;
  if (slots) {
    json_object *arr = NULL;
    if (json_object_object_get_ex(slots, "slots", &arr))
      for (size_t i = 0; i < json_object_array_length(arr); i++) {
        json_object *x = json_object_array_get_idx(arr, i);
        if (air_int(x, "active")) {
          active = air_int(x, "physical");
          break;
        }
      }
  }
  if (!active && cards)
    active = air_int(cards, "active_slot");
  air_num(o, "active_slot", active);
  json_object *profiles = json_object_new_array();
  json_object_object_add(o, "profiles", profiles);
  json_object *dir = json_object_new_array();
  const char *dnames[2] = {"sim_dir1", "sim_dir2"};
  for (int r = 0; r < 2; r++) {
    json_object *raw = NULL;
    json_object_object_get_ex(s->cache, dnames[r], &raw);
    json_object *d = raw_decoded(raw, "11", sim_ef_dir_decode);
    if (!d)
      continue;
    json_object *arr = NULL;
    if (json_object_object_get_ex(d, "profiles", &arr))
      for (size_t i = 0; i < json_object_array_length(arr); i++) {
        json_object *e = json_object_array_get_idx(arr, i);
        json_object *copy =
            json_tokener_parse(json_object_to_json_string(e));
        air_num(copy, "record", r + 1);
        json_object_array_add(dir, copy);
      }
    json_object_put(d);
  }
  if (cards) {
    json_object *cs = NULL;
    if (json_object_object_get_ex(cards, "cards", &cs))
      for (size_t i = 0; i < json_object_array_length(cs); i++) {
        json_object *c = json_object_array_get_idx(cs, i);
        json_object *apps = NULL;
        if (!json_object_object_get_ex(c, "apps", &apps))
          continue;
        for (size_t j = 0; j < json_object_array_length(apps); j++) {
          json_object *a = json_object_array_get_idx(apps, j);
          json_object *p = json_object_new_object();
          air_num(p, "slot", air_int(c, "slot"));
          air_num(p, "app_index", air_int(a, "index"));
          air_text(p, "aid", air_str(a, "aid"));
          air_num(p, "state", air_int(a, "state"));
          air_text(p, "state_name", air_str(a, "state_name"));
          air_num(p, "type", air_int(a, "type"));
          air_bool(p, "active",
                   air_int(a, "index") == air_int(cards, "active_app") &&
                       air_int(c, "slot") == air_int(cards, "active_slot"));
          air_text(p, "label", "");
          air_bool(p, "listed", FALSE);
          for (size_t k = 0; k < json_object_array_length(dir); k++) {
            json_object *d = json_object_array_get_idx(dir, k);
            if (!g_ascii_strcasecmp(air_str(d, "aid"), air_str(a, "aid"))) {
              if (*air_str(d, "label"))
                air_text(p, "label", air_str(d, "label"));
              air_bool(p, "listed", TRUE);
              air_num(p, "record", air_int(d, "record"));
              break;
            }
          }
          json_object_array_add(profiles, p);
        }
      }
  }
  for (size_t k = 0; k < json_object_array_length(dir); k++) {
    json_object *d = json_object_array_get_idx(dir, k);
    const char *aid = air_str(d, "aid");
    if (!*aid)
      continue;
    gboolean found = FALSE;
    for (size_t j = 0; j < json_object_array_length(profiles); j++)
      if (!g_ascii_strcasecmp(
              air_str(json_object_array_get_idx(profiles, j), "aid"), aid)) {
        found = TRUE;
        break;
      }
    if (found)
      continue;
    json_object *p = json_object_new_object();
    air_num(p, "slot", active ? active : 1);
    air_num(p, "app_index", 0);
    air_text(p, "aid", aid);
    air_text(p, "label", air_str(d, "label"));
    air_num(p, "state", 0);
    air_text(p, "state_name", "not_detected");
    air_num(p, "type", 0);
    air_bool(p, "active", FALSE);
    air_bool(p, "listed", TRUE);
    air_num(p, "record", air_int(d, "record"));
    json_object_array_add(profiles, p);
  }
  json_object_put(dir);
  if (slots)
    json_object_put(slots);
  if (cards)
    json_object_put(cards);
  return o;
}
static json_object *sim_start(AirService *s, const char *method,
                              json_object *args) {
  if (!strcmp(method, "mode")) {
    const char *mode = air_str(args, "mode");
    if (strcmp(mode, "manual") && strcmp(mode, "auto"))
      return air_error("INVALID_MODE", "Mode must be manual or auto");
    g_strlcpy(s->sim_mode, mode, sizeof(s->sim_mode));
    s->sim_auto_tried = 0;
    if (!strcmp(mode, "auto"))
      air_sim_refresh(s);
    json_object *o = air_ok();
    air_text(o, "mode", s->sim_mode);
    return o;
  }
  if (!s->control_ready)
    return air_error("TRANSPORT_OFFLINE", "Control transport is not ready");
  if (air_job_running(s->radio_job) || air_job_running(s->cell_job) ||
      air_job_running(s->sim_job))
    return air_error("BUSY", "Another modem operation is running");
  int slot = (int)air_int(args, "slot");
  if (slot < 1 || slot > 5)
    return air_error("INVALID_SLOT", "Invalid SIM slot");
  char slot_text[20], aid[80] = {0};
  g_snprintf(slot_text, sizeof(slot_text), "%d", slot);
  if (!strcmp(method, "profile")) {
    const char *a = air_str(args, "aid");
    size_t n = strlen(a);
    if (n < 2 || n > 64 || (n & 1))
      return air_error("INVALID_AID", "Invalid USIM application id");
    for (size_t i = 0; i < n; i++)
      if (!g_ascii_isxdigit(a[i]))
        return air_error("INVALID_AID", "Invalid USIM application id");
    g_strlcpy(aid, a, sizeof(aid));
  } else if (strcmp(method, "slot"))
    return air_error("INVALID_ACTION", "Unknown SIM action");
  const char *action = !strcmp(method, "slot") ? "sim_slot" : "sim_profile";
  AirJob *j = air_job_new(s, action);
  s->sim_job = j;
  GError *e = NULL;
  GSubprocessLauncher *l = g_subprocess_launcher_new(
      G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE);
  const char *argv[6];
  int k = 0;
  argv[k++] = s->cli_path;
  argv[k++] = "sim";
  argv[k++] = method;
  argv[k++] = slot_text;
  if (!strcmp(method, "profile"))
    argv[k++] = aid;
  argv[k] = NULL;
  j->process = g_subprocess_launcher_spawnv(l, argv, &e);
  g_object_unref(l);
  if (!j->process) {
    air_job_finish(j, air_error("SIM_WORKER",
                                e ? e->message : "Cannot start worker"));
    g_clear_error(&e);
    return job_ack(j);
  }
  air_job_phase(j, "starting");
  g_subprocess_communicate_utf8_async(j->process, NULL, NULL, cell_done, j);
  return job_ack(j);
}
enum {
  P_ACTION,
  P_RAT,
  P_BAND,
  P_PCI,
  P_ARFCN,
  P_SCS,
  P_ID,
  P_CONFIG,
  P_CLEAR_CELL,
  P_SLOT,
  P_AID,
  P_MODE,
  __P_MAX
};
static const struct blobmsg_policy policy[__P_MAX] = {
    [P_ACTION] = {.name = "action", .type = BLOBMSG_TYPE_STRING},
    [P_RAT] = {.name = "rat", .type = BLOBMSG_TYPE_STRING},
    [P_BAND] = {.name = "band", .type = BLOBMSG_TYPE_INT32},
    [P_PCI] = {.name = "pci", .type = BLOBMSG_TYPE_INT32},
    [P_ARFCN] = {.name = "arfcn", .type = BLOBMSG_TYPE_INT32},
    [P_SCS] = {.name = "scs", .type = BLOBMSG_TYPE_INT32},
    [P_ID] = {.name = "id", .type = BLOBMSG_TYPE_STRING},
    [P_CONFIG] = {.name="config",.type=BLOBMSG_TYPE_TABLE},
    [P_CLEAR_CELL] = {.name="clear_cell_lock",.type=BLOBMSG_TYPE_BOOL},
    [P_SLOT] = {.name = "slot", .type = BLOBMSG_TYPE_INT32},
    [P_AID] = {.name = "aid", .type = BLOBMSG_TYPE_STRING},
    [P_MODE] = {.name = "mode", .type = BLOBMSG_TYPE_STRING}};
static int dispatch(struct ubus_context *bus, struct ubus_object *obj,
                    struct ubus_request_data *req, const char *method,
                    struct blob_attr *msg) {
  AirService *s = service;
  json_object *o = NULL;
  char *raw = msg ? blobmsg_format_json(msg, TRUE) : NULL;
  json_object *a = raw ? json_tokener_parse(raw) : NULL;
  free(raw);
  if (!a)
    a = json_object_new_object();
  if (!strcmp(obj->name, "ckb01.modem"))
    o = !strcmp(method, "capabilities") ? caps() : snapshot(s);
  else if(!strcmp(obj->name,"ckb01.radio")) {
    if(!strcmp(method,"status")||!strcmp(method,"read")) {
      o=json_tokener_parse(json_object_to_json_string(s->radio));
      json_object_object_add(o,"modem",snapshot(s));
      json_object_object_add(o,"job",s->radio_job?json_object_get(s->radio_job->state):json_tokener_parse("{\"state\":\"idle\"}"));
      char *file=radio_file(s,"radio-transaction.json");json_object_object_add(o,"transaction",read_json(file));g_free(file);
    } else o=radio_start(s,method,a);
  }
  else if (!strcmp(obj->name, "ckb01.cell")) {
    if (!strcmp(method, "status")) {
      o = json_tokener_parse(json_object_to_json_string(s->cell));
      json_object_object_add(o,"recovery",recovery_status(s));
      json_object_object_add(o,"last_scan",last_scan(s));
      json_object_object_add(o,"scs_evidence",json_object_get(s->scs_records));
      air_num(o,"scs_observation_samples",MIN(s->scs_streak,3));
    }
    else if (!strcmp(method, "job"))
      o = s->cell_job ? json_object_get(s->cell_job->state)
                      : json_tokener_parse("{\"state\":\"idle\"}");
    else
      o = cell_start(s, a);
  } else if (!strcmp(obj->name, "ckb01.sim")) {
    if (!strcmp(method, "status"))
      o = sim_status(s);
    else
      o = sim_start(s, method, a);
  } else if (!strcmp(obj->name, "ckb01.job")) {
    AirJob *j = g_hash_table_lookup(s->jobs, air_str(a, "id"));
    if (!j)
      o = air_error("NOT_FOUND", "No such job");
    else if (!strcmp(method, "cancel")) {
      if ((j == s->cell_job||j==s->radio_job||j==s->sim_job) && j->process) {
        child_term(j);
        o = job_ack(j);
      } else
        o = json_object_get(j->state);
    } else
      o = json_object_get(j->state);
  }
  if (!o)
    o = air_error("INVALID_REQUEST", "Unknown request");
  struct blob_buf b = {0};
  blob_buf_init(&b, 0);
  blobmsg_add_json_from_string(
      &b, json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN));
  ubus_send_reply(bus, req, b.head);
  blob_buf_free(&b);
  json_object_put(o);
  json_object_put(a);
  return 0;
}
#define METHOD(n) UBUS_METHOD(n, dispatch, policy)
static const struct ubus_method radio_methods[]={METHOD("status"),METHOD("read"),METHOD("apply"),METHOD("restore"),METHOD("defaults")};
static const struct ubus_method modem_methods[] = {
    METHOD("status"), METHOD("metrics"), METHOD("capabilities")};
static const struct ubus_method cell_methods[] = {
    METHOD("status"), METHOD("job"), METHOD("start")};
static const struct ubus_method job_methods[] = {METHOD("get"),
                                                 METHOD("cancel")};
static const struct ubus_method sim_methods[] = {
    METHOD("status"), METHOD("slot"), METHOD("profile"), METHOD("mode")};
static struct ubus_object_type types[] = {
    UBUS_OBJECT_TYPE("ckb01.modem", modem_methods),
    UBUS_OBJECT_TYPE("ckb01.cell", cell_methods),
    UBUS_OBJECT_TYPE("ckb01.job", job_methods),
    UBUS_OBJECT_TYPE("ckb01.radio",radio_methods),
    UBUS_OBJECT_TYPE("ckb01.sim", sim_methods)};
static struct ubus_object objects[] = {
    {.name = "ckb01.modem",
     .type = &types[0],
     .methods = modem_methods,
     .n_methods = G_N_ELEMENTS(modem_methods)},
    {.name = "ckb01.cell",
     .type = &types[1],
     .methods = cell_methods,
     .n_methods = G_N_ELEMENTS(cell_methods)},
    {.name = "ckb01.job",
     .type = &types[2],
     .methods = job_methods,
     .n_methods = G_N_ELEMENTS(job_methods)},
    {.name="ckb01.radio",.type=&types[3],.methods=radio_methods,.n_methods=G_N_ELEMENTS(radio_methods)},
    {.name="ckb01.sim",.type=&types[4],.methods=sim_methods,.n_methods=G_N_ELEMENTS(sim_methods)}};
static void bus_lost(struct ubus_context *c) {
  (void)c;
  service->bus_lost = TRUE;
}
static gboolean bus_event(gint fd, GIOCondition cond, gpointer data) {
  (void)fd;
  AirService *s = data;
  if (cond & (G_IO_HUP | G_IO_ERR)) {
    s->bus_lost = TRUE;
    return G_SOURCE_REMOVE;
  }
  ubus_handle_event(s->bus);
  return !s->bus_lost;
}
static void bus_connect(AirService *s) {
  if (s->bus && !s->bus_lost)
    return;
  if (s->bus) {
    ubus_free(s->bus);
    s->bus = NULL;
    s->bus_watch = 0;
  }
  s->bus = ubus_connect(s->ubus_path);
  if (!s->bus)
    return;
  s->bus->connection_lost = bus_lost;
  s->bus_lost = FALSE;
  for (unsigned i = 0; i < G_N_ELEMENTS(objects); i++) {
    objects[i].id = 0;
    types[i].id = 0;
    int rc = ubus_add_object(s->bus, &objects[i]);
    if (rc)
      g_printerr("publish %s: %s\n", objects[i].name, ubus_strerror(rc));
  }
  s->bus_watch = g_unix_fd_add(s->bus->sock.fd, G_IO_IN | G_IO_HUP | G_IO_ERR,
                               bus_event, s);
}
static gboolean tick(gpointer data) {
  AirService *s = data;
  bus_connect(s);
  if (s->stopping) {
    if (!air_job_running(s->cell_job) && !air_job_running(s->radio_job) &&
        !air_job_running(s->sim_job) && !s->qpending)
      g_main_loop_quit(s->loop);
    return G_SOURCE_CONTINUE;
  }
  air_qmi_tick(s);
  if (s->cycle % 3 == 0)
    poll_cell(s);
  if(s->cycle % 3==0)poll_radio(s);
  s->cycle++;
  return G_SOURCE_CONTINUE;
}
static gboolean stop_drain(gpointer data) {
  AirService *s = data;
  if (!air_job_running(s->cell_job) && !air_job_running(s->radio_job) &&
      !air_job_running(s->sim_job) && !s->qpending && !s->opening) {
    air_qmi_shutdown(s);
    g_main_loop_quit(s->loop);
    return G_SOURCE_REMOVE;
  }
  return G_SOURCE_CONTINUE;
}
static gboolean stop_service(gpointer data) {
  AirService *s = data;
  if (!s->stopping) {
    s->stopping = TRUE;
    child_term(s->cell_job);
    child_term(s->radio_job);
    child_term(s->sim_job);
    air_qmi_shutdown(s);
    if (stop_drain(s) == G_SOURCE_CONTINUE)
      g_timeout_add(100, stop_drain, s);
  }
  return G_SOURCE_CONTINUE;
}
int main(int argc, char **argv) {
  umask(0077);
  AirService s = {0};
  service = &s;
  s.config_dir = g_strdup("/etc/ckb01-modem");
  s.cli_path = g_strdup("/usr/sbin/ckb01-modem");
  s.state_dir = g_strdup("/tmp");
  char *import_scs=NULL;
  GOptionEntry options[] = {
      {"import-scs-proof",0,0,G_OPTION_ARG_FILENAME,&import_scs,"Import a verified historical lock report (no radio write)",NULL},
      {"config-dir", 0, 0, G_OPTION_ARG_FILENAME, &s.config_dir,
       "Runtime configuration directory", NULL},
      {"ubus", 0, 0, G_OPTION_ARG_FILENAME, &s.ubus_path, "ubus socket", NULL},
      {"state-dir", 0, 0, G_OPTION_ARG_FILENAME, &s.state_dir,
       "Runtime state directory", NULL},
      {"cli", 0, 0, G_OPTION_ARG_FILENAME, &s.cli_path, "Existing cell CLI",
       NULL},
      {NULL}};
  GOptionContext *opts =
      g_option_context_new("- Air 5 dedicated management (no WDS ownership)");
  g_option_context_add_main_entries(opts, options, NULL);
  GError *e = NULL;
  if (!g_option_context_parse(opts, &argc, &argv, &e)) {
    g_printerr("%s\n", e->message);
    return 2;
  }
  g_mkdir_with_parents(s.config_dir, 0700);
  char *scs_file=scs_path(&s);s.scs_records=read_json(scs_file);g_free(scs_file);
  if(!s.scs_records||!json_object_is_type(s.scs_records,json_type_array)){if(s.scs_records)json_object_put(s.scs_records);s.scs_records=json_object_new_array();}
  if(import_scs){json_object *raw=read_json(import_scs),*proof=air_scs_proof(raw);int rc=air_int(proof,"ok")?0:1;if(!rc)scs_add(&s,proof);g_print("%s\n",json_object_to_json_string(proof));json_object_put(proof);if(raw)json_object_put(raw);return rc;}
  s.cache = air_ok();
  g_strlcpy(s.sim_mode, "manual", sizeof(s.sim_mode));
  s.radio=air_error("TRANSPORT_OFFLINE","Waiting for radio preferences");
  s.cell = air_error("TRANSPORT_OFFLINE", "Waiting for control transport");
  s.jobs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, job_free);
  jobs_load(&s);
  s.cancel = g_cancellable_new();
  s.loop = g_main_loop_new(NULL, FALSE);
  bus_connect(&s);
  g_unix_signal_add(SIGTERM, stop_service, &s);
  g_unix_signal_add(SIGINT, stop_service, &s);
  g_timeout_add_seconds(5, tick, &s);
  tick(&s);
  g_main_loop_run(s.loop);
  if (s.bus)
    ubus_free(s.bus);
  return 0;
}
