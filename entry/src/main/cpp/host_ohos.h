#ifndef HOST_OHOS_H
#define HOST_OHOS_H

#ifdef __cplusplus
extern "C" {
#endif

void host_set_mac_address(const unsigned char *addr, int len);
const unsigned char *host_get_mac_address(int *len);
int host_parse_mac_address(const char *str);

#define HOST_DEFAULT_NAME "FlowCast"
void host_set_name(const char *name);
const char *host_get_name(void);

void host_set_pem_path(const char *path);
const char *host_get_pem_path(void);

void host_dump_txt(const char *label, const char *txt, int len);

#ifdef __cplusplus
}
#endif
#endif
