"""Pure plan renderer for M8 review. No subprocess/network/file writes at import."""
import ipaddress,json,re,uuid
from urllib.parse import urlsplit

PROFILE='/etc/NetworkManager/system-connections/km3-backup-uplink.nmconnection'
RULE='/etc/udev/rules.d/99-km3-backup-uplink.rules'
RULE_DIRS=('/etc/udev/rules.d','/usr/lib/udev/rules.d')
RULE_BASENAME='99-km3-backup-uplink.rules'

def rule_path(site):
    directory=site.get('udev_rules_dir',RULE_DIRS[0])
    require(type(directory) is str and directory in RULE_DIRS,'unsupported udev_rules_dir')
    return directory+'/'+RULE_BASENAME
FIELDS={'expected_serial','expected_boot','expected_config_sha256','iface','main_iface','direct_iface','direct_cidr','usb_vendor','usb_product','usb_driver','usb_id_path','usb_interface_number','route_metric','dns_priority','autoconnect_priority','health_url','rollback_seconds','run_id'}

def require(ok,message):
    if not ok:raise ValueError(message)

def render(site):
    require(set(site) in [FIELDS,FIELDS|{'udev_rules_dir'}],'site fields differ from review schema')
    selected_rule=rule_path(site)
    for key in ['iface','main_iface','direct_iface']:
        require(isinstance(site[key],str) and re.fullmatch(r'[A-Za-z][A-Za-z0-9_-]{0,14}',site[key]),'invalid interface')
    require(len({site[k] for k in ['iface','main_iface','direct_iface']})==3,'interfaces overlap')
    for key in ['usb_vendor','usb_product']:require(re.fullmatch('[0-9a-f]{4}',site[key]) is not None,'invalid USB identity')
    require(site['usb_driver']=='cdc_ether','only reviewed cdc_ether ECM supported')
    require(re.fullmatch('[0-9a-f]{2}',site['usb_interface_number']) is not None,'invalid USB interface')
    require(re.fullmatch(r'[A-Za-z0-9_.:-]{1,160}',site['usb_id_path']) is not None,'invalid exact USB path')
    require(type(site['route_metric']) is int and 1<=site['route_metric']<=4294967295,'invalid metric')
    require(type(site['dns_priority']) is int and 1<=site['dns_priority']<=32767,'invalid DNS priority')
    require(type(site['autoconnect_priority']) is int and 1<=site['autoconnect_priority']<=999,'invalid autoconnect priority')
    require(type(site['rollback_seconds']) is int and 180<=site['rollback_seconds']<=900,'invalid rollback duration')
    require(re.fullmatch('[A-Za-z0-9_-]{1,48}',site['run_id']) is not None,'invalid run ID')
    require(re.fullmatch('[0-9a-f]{64}',site['expected_config_sha256']) is not None,'invalid config digest')
    require(re.fullmatch('[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}',site['expected_boot']) is not None,'invalid boot ID')
    require(re.fullmatch('[A-Za-z0-9_-]{1,64}',site['expected_serial']) is not None,'invalid serial')
    direct=ipaddress.IPv4Interface(site['direct_cidr']);require(direct.ip not in [direct.network.network_address,direct.network.broadcast_address],'invalid direct host')
    url=urlsplit(site['health_url']);require(url.scheme=='https' and url.hostname and not url.username and not url.password and not url.query and not url.fragment and url.path,'invalid public health URL')
    require(re.fullmatch(r'[A-Za-z0-9.-]+',url.hostname) is not None,'invalid hostname')
    ident=str(uuid.uuid5(uuid.NAMESPACE_DNS,'km3.backup-uplink.'+site['expected_serial']+'.'+site['iface']))
    profile=('''[connection]
id=km3-backup-uplink
uuid={uuid}
type=ethernet
interface-name={iface}
autoconnect=true
autoconnect-priority={autoconnect_priority}

[ethernet]

[ipv4]
method=auto
route-metric={route_metric}
dns-priority={dns_priority}
ignore-auto-dns=false
never-default=false
dhcp-timeout=45

[ipv6]
method=disabled
'''.format(uuid=ident,**site))
    rule=('ACTION=="add|change|move", SUBSYSTEM=="net", KERNEL=="{iface}", '
          'ENV{{ID_NET_DRIVER}}=="{usb_driver}", ENV{{ID_PATH}}=="{usb_id_path}", '
          'ENV{{ID_USB_INTERFACE_NUM}}=="{usb_interface_number}", '
          'ATTRS{{idVendor}}=="{usb_vendor}", ATTRS{{idProduct}}=="{usb_product}", '
          'ENV{{ID_MM_CANDIDATE}}:="0", ENV{{ID_MM_PORT_IGNORE}}:="1"\n').format(**site)
    return {'profile_uuid':ident,'files':{PROFILE:profile,selected_rule:rule},'rollback_runtime_policy':'stop only target backup connection; no backup IPv4/default route; restore exact two generated files; preserve main/direct/AT/security; target may remain an NM-disconnected object with a new ifindex'}
