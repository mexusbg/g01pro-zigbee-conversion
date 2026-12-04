"""Add the G01Pro's pinned HTTPS maintenance path to the checked-out Realtek SDK."""

import argparse
import hashlib
from pathlib import Path
import ssl


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f"Expected one SDK match for {old!r}")
    return source.replace(old, new)


def configure_task(path, certificate, diagnostics):
    der = ssl.PEM_cert_to_DER_cert(certificate.read_text(encoding="ascii"))
    digest = ", ".join(f"0x{byte:02x}" for byte in hashlib.sha256(der).digest())
    path.with_name("g01pro-maintenance-pin.h").write_text(
        f"static const unsigned char g01pro_certificate_sha256[32] = {{ {digest} }};\n",
        encoding="ascii",
    )
    source = path.read_text(encoding="ascii")
    diagnostic_flag = '#define G01PRO_DIAGNOSTICS\n' if diagnostics else ''
    source = replace_once(source, '#endif\nvoid http_update_ota_task',
                          diagnostic_flag + '#include "g01pro-maintenance.h"\n#endif\nvoid http_update_ota_task')
    source = replace_once(source, 'Recovery bridge r2 button window',
                          'Maintenance bridge r3 button window')
    source = replace_once(source, '\tret = http_update_ota(HOST, PORT, RESOURCE);', '''
    if (g01pro_update_lock) {
        xSemaphoreTake(g01pro_update_lock, portMAX_DELAY);
    }
    ret = http_update_ota(HOST, PORT, RESOURCE);
    if (g01pro_update_lock) {
#ifdef G01PRO_DIAGNOSTICS
        g01pro_note_ota_result(ret);
#endif
        xSemaphoreGive(g01pro_update_lock);
    }''')
    source = replace_once(source, 'void example_ota_http(void){', '''void example_ota_http(void){
        g01pro_update_lock = xSemaphoreCreateMutex();
        if (g01pro_update_lock &&
            xTaskCreate(g01pro_maintenance_task, "g01pro_maintenance", 2304, NULL,
                        tskIDLE_PRIORITY + 1, NULL) != pdPASS) {
            printf("\\n[G01Pro] Could not start HTTPS maintenance task\\n");
        }''')
    path.write_text(source, encoding="ascii")


def configure_https(path):
    source = path.read_bytes().decode("latin1").replace("\r\n", "\n")
    start = source.index('int https_update_ota(char *host, int port, char *resource)')
    end = source.index('\n#endif', start)
    function = source[start:end]
    changes = [
        ('int https_update_ota(char *host, int port, char *resource)', '''
int g01pro_https_update_ota(char *host, int port, char *resource,
                           const unsigned char *certificate_sha256)'''),
        ('restart_https_ota:\n\tredirect_server_port = 0;', '''restart_https_ota:
    redirect_server_port = 0;
    mbedtls_net_init(&server_fd);
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&conf);'''),
        ('\n\tmbedtls_net_init(&server_fd);\n\tmbedtls_ssl_init(&ssl);\n\tmbedtls_ssl_config_init(&conf);', ''),
        ('mbedtls_net_recv, NULL);', 'mbedtls_net_recv, mbedtls_net_recv_timeout);'),
        ('\tmbedtls_ssl_conf_rng(&conf, my_random, NULL);', '''
    mbedtls_ssl_conf_rng(&conf, my_random, NULL);
    if (certificate_sha256) {
        mbedtls_ssl_conf_read_timeout(&conf, 5000);
    }'''),
        ('\tprintf("SSL ciphersuite %s\\n", mbedtls_ssl_get_ciphersuite(&ssl));', '''
    ret = -1;
    if (certificate_sha256) {
        unsigned char digest[32];
        const mbedtls_x509_crt *peer = mbedtls_ssl_get_peer_cert(&ssl);
        if (!peer) {
            goto update_ota_exit;
        }
        mbedtls_sha256(peer->raw.p, peer->raw.len, digest, 0);
        if (memcmp(digest, certificate_sha256, sizeof(digest)) != 0) {
            goto update_ota_exit;
        }
    }'''),
        ('\tsprintf((char*)request,', '\tif (!request) {\n\t\tgoto update_ota_exit;\n\t}\n\tsprintf((char*)request,'),
        ('\tret = mbedtls_ssl_write(&ssl, request, strlen((char*)request));\n\tif(ret < 0){', '''
    if (mbedtls_ssl_write(&ssl, request, strlen((char*)request)) != (int)strlen((char*)request)) {'''),
        ('\t\t\tidx = read_bytes;\n\t\t\tmemset(&rsp_result', '''
            if (certificate_sha256 && read_bytes >= 14) {
                if (!memcmp(alloc, "HTTP/1.1 204 ", 13)) {
                    ret = 1; /* No update offered by the maintenance server. */
                    goto update_ota_exit;
                }
                if (!memcmp(alloc, "HTTP/1.1 202 ", 13)) {
                    ret = 2; /* Request to enter Gecko using the radio's hardware pins. */
                    goto update_ota_exit;
                }
            }
            idx = read_bytes;
            memset(&rsp_result'''),
        ('\tif(redirect_server_port != 0){', '''
    if (port_str) {
        vPortFree(port_str);
        port_str = NULL;
    }
    if (!certificate_sha256 && redirect_server_port != 0) {'''),
    ]
    for old, new in changes:
        function = replace_once(function, old, new)
    function = replace_once(function, '\tota_update_free(redirect_resource);', '''
    ota_update_free(redirect_resource);
    redirect = NULL;
    redirect_server_host = NULL;
    redirect_resource = NULL;''')
    wrapper = '''
int https_update_ota(char *host, int port, char *resource)
{
    return g01pro_https_update_ota(host, port, resource, NULL);
}
'''
    source = source[:start] + function + wrapper + source[end:]
    include = '#include "mbedtls/sha256.h"\n'
    source = replace_once(source, '#ifdef HTTPS_OTA_UPDATE\n\nstatic int my_random',
                          '#ifdef HTTPS_OTA_UPDATE\n' + include + '\nstatic int my_random')
    path.write_bytes(source.encode("latin1"))


def use_direct_socket(path):
    source = path.read_bytes().decode("latin1")
    declaration = 'int g01pro_https_update_ota(char *host, int port, char *resource,'
    socket_helper = '''static int g01pro_connect_ipv4(mbedtls_net_context *server, const char *host, int port)
{
    struct sockaddr_in address = {0};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = inet_addr(host);
    if (address.sin_addr.s_addr == INADDR_NONE) {
        return -1;
    }
    server->fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server->fd < 0) {
        return -1;
    }
    /* The caller owns the descriptor on success and failure. */
    return connect(server->fd, (struct sockaddr *)&address, sizeof(address));
}

'''
    source = replace_once(source, declaration, socket_helper + declaration)
    source = replace_once(source,
                          '\tport_str = https_itoa (port);\n\tif((ret = mbedtls_net_connect(&server_fd, host, port_str, MBEDTLS_NET_PROTO_TCP)) != 0) {', '''
    if (certificate_sha256) {
        ret = g01pro_connect_ipv4(&server_fd, host, port);
    } else {
        port_str = https_itoa(port);
        ret = mbedtls_net_connect(&server_fd, host, port_str, MBEDTLS_NET_PROTO_TCP);
    }
    if (ret != 0) {''')
    path.write_bytes(source.encode("latin1"))


def report_build(path, build):
    source = path.read_bytes().decode("latin1")
    start = source.index('int g01pro_https_update_ota(')
    end = source.index('int https_update_ota(', start)
    function = source[start:end]
    function = replace_once(function, '\t/*send https request*/', f'''
    const char *agent = certificate_sha256 ? "User-Agent: G01Pro-maintenance-r{build}\\r\\n" : "";
    /*send https request*/''')
    function = replace_once(function, 'strlen("\\r\\n\\r\\n") + 1);',
                            'strlen("\\r\\n\\r\\n") + strlen(agent) + 1);')
    function = replace_once(function, '"GET /%s HTTP/1.1\\r\\nHost: %s\\r\\n\\r\\n", resource, host);',
                            '"GET /%s HTTP/1.1\\r\\nHost: %s\\r\\n%s\\r\\n", resource, host, agent);')
    path.write_bytes((source[:start] + function + source[end:]).encode("latin1"))


def report_diagnostics(path):
    source = path.read_bytes().decode("latin1")
    start = source.index('int g01pro_https_update_ota(')
    end = source.index('int https_update_ota(', start)
    function = source[start:end]
    function = replace_once(function, '    /*send https request*/', '''
    char diagnostics[160] = "";
    if (certificate_sha256) {
        int length = g01pro_diagnostic_headers(diagnostics, sizeof(diagnostics));
        if (length < 0 || (size_t)length >= sizeof(diagnostics)) {
            goto update_ota_exit;
        }
    }
    /*send https request*/''')
    function = replace_once(function, '+ strlen(agent) + 1);', '+ strlen(agent) + strlen(diagnostics) + 1);')
    function = replace_once(function, 'Host: %s\\r\\n%s\\r\\n", resource, host, agent);',
                            'Host: %s\\r\\n%s%s\\r\\n", resource, host, agent, diagnostics);')
    function = replace_once(function, 'update_ota_exit:\n', '''update_ota_exit:
    if (certificate_sha256 && rsp_result.status_code == 200) {
        g01pro_note_ota_result(ret);
    }
''')
    declarations = '''extern int g01pro_diagnostic_headers(char *headers, size_t capacity);
extern void g01pro_note_ota_result(int result);

'''
    path.write_bytes((source[:start] + declarations + function + source[end:]).encode("latin1"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sdk", type=Path)
    parser.add_argument("certificate", type=Path)
    parser.add_argument("--direct-socket", action="store_true")
    parser.add_argument("--report-build", type=int)
    parser.add_argument("--diagnostics", action="store_true")
    args = parser.parse_args()
    if args.diagnostics and args.report_build is None:
        parser.error("--diagnostics requires --report-build")
    configure_task(args.sdk / "component/common/example/ota_http/example_ota_http.c",
                   args.certificate, args.diagnostics)
    ota_source = args.sdk / "component/soc/realtek/amebad/misc/rtl8721d_ota.c"
    configure_https(ota_source)
    if args.direct_socket:
        use_direct_socket(ota_source)
    if args.report_build is not None:
        report_build(ota_source, args.report_build)
    if args.diagnostics:
        report_diagnostics(ota_source)
