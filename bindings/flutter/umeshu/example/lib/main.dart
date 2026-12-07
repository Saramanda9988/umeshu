import 'package:material_ui/material_ui.dart';
import 'package:umeshu/umeshu.dart';

void main() => runApp(const MaterialApp(home: RuntimeExample()));

class RuntimeExample extends StatefulWidget {
  const RuntimeExample({super.key});

  @override
  State<RuntimeExample> createState() => _RuntimeExampleState();
}

class _RuntimeExampleState extends State<RuntimeExample> {
  final _path = TextEditingController();
  final _runtime = Umeshu.instance;
  bool _supported = false;
  bool _launching = false;
  String _status = 'Checking device support…';
  String _result = '';

  @override
  void initState() {
    super.initState();
    _loadBackend();
  }

  Future<void> _loadBackend() async {
    try {
      final supported = await _runtime.isSupported();
      final info = supported ? await _runtime.backendInfo() : null;
      if (!mounted) return;
      setState(() {
        _supported = supported;
        _status = info == null
            ? 'Unsupported device'
            : 'Supported device\nx86: ${info.readyForX86 ? "ready" : "missing ${info.missingForX86.join(", ")}"}'
                  '\nx64: ${info.readyForX64 ? "ready" : "missing ${info.missingForX64.join(", ")}"}';
      });
    } on UmeshuException catch (error) {
      if (mounted) setState(() => _status = error.toString());
    }
  }

  Future<void> _launch() async {
    final path = _path.text.trim();
    setState(() {
      _launching = true;
      _result = '';
    });
    try {
      final result = await _runtime.launch(
        UmeshuLaunchRequest(title: 'Umeshu example', gameDir: path),
      );
      if (mounted) setState(() => _result = result.summary);
    } on UmeshuException catch (error) {
      if (mounted) setState(() => _result = error.toString());
    } finally {
      if (mounted) setState(() => _launching = false);
    }
  }

  @override
  void dispose() {
    _path.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) => Scaffold(
    appBar: AppBar(title: const Text('Umeshu')),
    body: ListView(
      padding: const EdgeInsets.all(20),
      children: [
        Text(_status),
        const SizedBox(height: 20),
        TextField(
          controller: _path,
          decoration: const InputDecoration(labelText: 'Game directory'),
          onChanged: (_) => setState(() {}),
        ),
        const SizedBox(height: 12),
        FilledButton(
          onPressed: _supported && !_launching && _path.text.trim().isNotEmpty
              ? _launch
              : null,
          child: Text(_launching ? 'Game running…' : 'Launch'),
        ),
        if (_result.isNotEmpty) Text(_result),
      ],
    ),
  );
}
