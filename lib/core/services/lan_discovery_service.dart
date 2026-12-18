import 'dart:async';
import 'dart:convert';
import 'dart:io';

class LanRoomInfo {
  final String hostIp;
  final int port;
  final String romName;
  final DateTime lastSeen;

  LanRoomInfo({
    required this.hostIp,
    required this.port,
    required this.romName,
    required this.lastSeen,
  });
}

/// 轻量级 UDP 局域网房间发现服务（端口 45679），无额外第三方依赖。
class LanDiscoveryService {
  static const int discoveryPort = 45679;
  static const String _magic = 'ALPHAGBA_LAN_V1';

  RawDatagramSocket? _broadcastSocket;
  Timer? _broadcastTimer;

  RawDatagramSocket? _listenSocket;
  final Map<String, LanRoomInfo> _rooms = {};
  final StreamController<List<LanRoomInfo>> _roomsCtrl =
      StreamController<List<LanRoomInfo>>.broadcast();
  Timer? _pruneTimer;

  Stream<List<LanRoomInfo>> get roomsStream => _roomsCtrl.stream;

  Future<void> startBroadcasting({
    required int tcpPort,
    required String romName,
  }) async {
    stopBroadcasting();
    try {
      final socket = await RawDatagramSocket.bind(
        InternetAddress.anyIPv4,
        0,
        reuseAddress: true,
      );
      socket.broadcastEnabled = true;
      _broadcastSocket = socket;

      final safeName = romName.replaceAll('|', ' ').trim();
      final payload = utf8.encode('$_magic|$tcpPort|$safeName');
      final broadcastAddr = InternetAddress('255.255.255.255');

      void sendBeacon() {
        try {
          _broadcastSocket?.send(payload, broadcastAddr, discoveryPort);
        } catch (_) {}
      }

      sendBeacon();
      _broadcastTimer = Timer.periodic(
        const Duration(seconds: 1),
        (_) => sendBeacon(),
      );
    } catch (_) {
      // 某些热点或路由器可能禁止 UDP 广播，此时仍支持手动输入 IP 直连
    }
  }

  void stopBroadcasting() {
    _broadcastTimer?.cancel();
    _broadcastTimer = null;
    _broadcastSocket?.close();
    _broadcastSocket = null;
  }

  Future<void> startListening({String? excludeLocalIp}) async {
    stopListening();
    _rooms.clear();
    _emitRooms();
    try {
      final socket = await RawDatagramSocket.bind(
        InternetAddress.anyIPv4,
        discoveryPort,
        reuseAddress: true,
      );
      _listenSocket = socket;
      socket.listen((event) {
        if (event != RawSocketEvent.read) return;
        final dg = socket.receive();
        if (dg == null) return;
        final text = utf8.decode(dg.data, allowMalformed: true);
        final parts = text.split('|');
        if (parts.length < 3 || parts[0] != _magic) return;
        final port = int.tryParse(parts[1]) ?? 45678;
        final romName = parts.sublist(2).join('|');
        final ip = dg.address.address;
        if (excludeLocalIp != null &&
            excludeLocalIp.isNotEmpty &&
            ip == excludeLocalIp) {
          return;
        }
        final key = '$ip:$port';
        _rooms[key] = LanRoomInfo(
          hostIp: ip,
          port: port,
          romName: romName.isEmpty ? 'GBA' : romName,
          lastSeen: DateTime.now(),
        );
        _emitRooms();
      });

      _pruneTimer = Timer.periodic(const Duration(seconds: 2), (_) {
        final now = DateTime.now();
        final before = _rooms.length;
        _rooms.removeWhere(
          (_, r) => now.difference(r.lastSeen).inSeconds > 5,
        );
        if (_rooms.length != before) {
          _emitRooms();
        }
      });
    } catch (_) {}
  }

  void stopListening() {
    _pruneTimer?.cancel();
    _pruneTimer = null;
    _listenSocket?.close();
    _listenSocket = null;
    _rooms.clear();
  }

  void _emitRooms() {
    if (!_roomsCtrl.isClosed) {
      final list = _rooms.values.toList()
        ..sort((a, b) => a.hostIp.compareTo(b.hostIp));
      _roomsCtrl.add(list);
    }
  }

  void dispose() {
    stopBroadcasting();
    stopListening();
    _roomsCtrl.close();
  }
}
