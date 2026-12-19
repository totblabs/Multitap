import 'dart:async';
import 'dart:ffi';
import 'dart:io';
import 'dart:isolate';

import 'connect_race.dart';

/// windows-roots-v1: the app on a Windows that has never met the server's
/// certificate authority.
///
/// Windows trusts every root of Microsoft's program but stores one only when
/// its own TLS first needs it. Dart reads the stored roots, once for each
/// isolate, so on a fresh Windows a valid certificate fails with
/// CERTIFICATE_VERIFY_FAILED until something else on the PC met that root
/// (Edge has its own list and does not help). After that failure only, Windows
/// is asked to check the same server itself. When Windows accepts it, the
/// stored roots are read again and the connection is tried once more.
///
/// Dart verifies the second attempt in full, as it did the first. Nothing is
/// skipped here, and this app adds no certificate to Windows.
class WindowsRoots {
  WindowsRoots({
    Future<bool> Function(String host, int port)? ask,
    SecurityContext Function()? load,
    Future<ConnectionTask<Socket>> Function(Uri uri, SecurityContext? roots)?
    connect,
    this.wait = const Duration(seconds: 5),
    this.quiet = const Duration(seconds: 10),
  }) : _ask = ask ?? windowsAcceptsServer,
       _load = load ?? (() => SecurityContext(withTrustedRoots: true)),
       _connect = connect ?? _open;

  static final instance = WindowsRoots();

  final Future<bool> Function(String host, int port) _ask;
  final SecurityContext Function() _load;
  final Future<ConnectionTask<Socket>> Function(Uri, SecurityContext?) _connect;

  /// How long a connection waits for Windows before it reports its own error.
  /// A later answer still serves the next connection.
  final Duration wait;

  /// Windows is not asked about the same server again within this time.
  final Duration quiet;

  /// Null: Dart's own default context.
  SecurityContext? _roots;
  final _asking = <String, Future<void>>{};
  final _answered = <String, Stopwatch>{};

  static Future<ConnectionTask<Socket>> _open(
    Uri uri,
    SecurityContext? roots,
  ) => SecureSocket.startConnect(uri.host, uri.port, context: roots);

  Future<ConnectionTask<Socket>> connect(Uri uri) async {
    final roots = _roots;
    var cancelled = false;
    var task = await _connect(uri, roots);
    Future<Socket> socket() async {
      try {
        return await task.socket;
      } on HandshakeException catch (error) {
        if (cancelled ||
            !'$error'.contains('CERTIFICATE_VERIFY_FAILED') ||
            !await _renewed(uri, roots) ||
            cancelled) {
          rethrow;
        }
      }
      task = await _connect(uri, _roots);
      if (cancelled) task.cancel();
      return task.socket;
    }

    return ConnectionTask.fromSocket(socket(), () {
      cancelled = true;
      task.cancel();
    });
  }

  /// Whether there are newer roots than the ones that just failed.
  Future<bool> _renewed(Uri uri, SecurityContext? failed) async {
    if (!identical(failed, _roots)) return true;
    final server = '${uri.host}:${uri.port}';
    final answered = _answered[server];
    if (answered != null && answered.elapsed < quiet) return false;
    await (_asking[server] ??= _renew(
      uri,
      server,
    )).timeout(wait, onTimeout: () {});
    return !identical(failed, _roots);
  }

  Future<void> _renew(Uri uri, String server) async {
    try {
      if (await _ask(uri.host, uri.port)) _roots = _load();
    } catch (_) {
      // The connection's own certificate error is the answer.
    } finally {
      _answered[server] = Stopwatch()..start();
      _asking.remove(server)?.ignore();
    }
  }
}

/// The client for every connection to a Multitap server. Each connection is
/// raced (connect_race.dart); [onConnected] hears what it took.
HttpClient brokerHttpClient({
  WindowsRoots? roots,
  void Function(ConnectRaceResult result)? onConnected,
}) {
  final client = HttpClient();
  client.connectionFactory = (uri, proxyHost, proxyPort) async {
    if (proxyHost != null && proxyPort != null) {
      return raceConnect(
        () => Socket.startConnect(proxyHost, proxyPort),
        onConnected: onConnected,
      );
    }
    // WebSocket.connect hands over a ws or wss address without a port as
    // port 0. HttpClient corrects that only for connections it opens itself.
    final secure = uri.isScheme('https');
    final target = uri.port == 0
        ? uri.replace(
            port: secure
                ? HttpClient.defaultHttpsPort
                : HttpClient.defaultHttpPort,
          )
        : uri;
    return raceConnect(
      !secure
          ? () => Socket.startConnect(target.host, target.port)
          : Platform.isWindows
          ? () => (roots ?? WindowsRoots.instance).connect(target)
          : () => SecureSocket.startConnect(target.host, target.port),
      onConnected: onConnected,
    );
  };
  return client;
}

/// Whether Windows' own TLS (WinHTTP, default checks) accepts this server.
/// One GET of the public /healthz: no account, cookie, sign-in or redirect.
Future<bool> windowsAcceptsServer(String host, int port) =>
    Isolate.run(() => _windowsAcceptsServer(host, port));

typedef _Handle = Pointer<Void>;
typedef _Text = Pointer<Uint16>;

bool _windowsAcceptsServer(String host, int port) {
  final system = '${Platform.environment['SystemRoot']}\\System32';
  final kernel = DynamicLibrary.open('$system\\kernel32.dll');
  final http = DynamicLibrary.open('$system\\winhttp.dll');
  final allocate = kernel
      .lookupFunction<
        Pointer<Void> Function(Uint32, IntPtr),
        Pointer<Void> Function(int, int)
      >('LocalAlloc');
  final free = kernel
      .lookupFunction<
        Pointer<Void> Function(Pointer<Void>),
        Pointer<Void> Function(Pointer<Void>)
      >('LocalFree');
  final open = http
      .lookupFunction<
        _Handle Function(_Text, Uint32, _Text, _Text, Uint32),
        _Handle Function(_Text, int, _Text, _Text, int)
      >('WinHttpOpen');
  final timeouts = http
      .lookupFunction<
        Int32 Function(_Handle, Int32, Int32, Int32, Int32),
        int Function(_Handle, int, int, int, int)
      >('WinHttpSetTimeouts');
  final connect = http
      .lookupFunction<
        _Handle Function(_Handle, _Text, Uint16, Uint32),
        _Handle Function(_Handle, _Text, int, int)
      >('WinHttpConnect');
  final openRequest = http
      .lookupFunction<
        _Handle Function(
          _Handle,
          _Text,
          _Text,
          _Text,
          _Text,
          Pointer<_Text>,
          Uint32,
        ),
        _Handle Function(
          _Handle,
          _Text,
          _Text,
          _Text,
          _Text,
          Pointer<_Text>,
          int,
        )
      >('WinHttpOpenRequest');
  final setOption = http
      .lookupFunction<
        Int32 Function(_Handle, Uint32, Pointer<Void>, Uint32),
        int Function(_Handle, int, Pointer<Void>, int)
      >('WinHttpSetOption');
  final send = http
      .lookupFunction<
        Int32 Function(
          _Handle,
          _Text,
          Uint32,
          Pointer<Void>,
          Uint32,
          Uint32,
          IntPtr,
        ),
        int Function(_Handle, _Text, int, Pointer<Void>, int, int, int)
      >('WinHttpSendRequest');
  final receive = http
      .lookupFunction<
        Int32 Function(_Handle, Pointer<Void>),
        int Function(_Handle, Pointer<Void>)
      >('WinHttpReceiveResponse');
  final closeHandle = http
      .lookupFunction<Int32 Function(_Handle), int Function(_Handle)>(
        'WinHttpCloseHandle',
      );

  const zeroed = 0x40; // LPTR
  const automaticProxy = 4; // WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
  const secure = 0x00800000; // WINHTTP_FLAG_SECURE
  const disableFeature = 63; // WINHTTP_OPTION_DISABLE_FEATURE
  const cookiesRedirectsSignIn = 1 | 2 | 4;

  final memory = <Pointer<Void>>[];
  final handles = <_Handle>[];
  Pointer<Void> take(int bytes) {
    final block = allocate(zeroed, bytes);
    if (block == nullptr) throw const OSError('LocalAlloc');
    memory.add(block);
    return block;
  }

  _Text text(String value) {
    final units = value.codeUnits;
    final block = take((units.length + 1) * 2).cast<Uint16>();
    block.asTypedList(units.length).setAll(0, units);
    return block;
  }

  bool keep(_Handle handle) {
    if (handle == nullptr) return false;
    handles.add(handle);
    return true;
  }

  try {
    final session = open(nullptr, automaticProxy, nullptr, nullptr, 0);
    if (!keep(session)) return false;
    if (timeouts(session, 4000, 4000, 4000, 4000) == 0) return false;
    final server = connect(session, text(host), port, 0);
    if (!keep(server)) return false;
    final request = openRequest(
      server,
      text('GET'),
      text('/healthz'),
      nullptr,
      nullptr,
      nullptr,
      secure,
    );
    if (!keep(request)) return false;
    final features = take(4).cast<Uint32>()..value = cookiesRedirectsSignIn;
    if (setOption(request, disableFeature, features.cast(), 4) == 0) {
      return false;
    }
    return send(request, nullptr, 0, nullptr, 0, 0, 0) != 0 &&
        receive(request, nullptr) != 0;
  } finally {
    for (final handle in handles.reversed) {
      closeHandle(handle);
    }
    for (final block in memory) {
      free(block);
    }
  }
}
