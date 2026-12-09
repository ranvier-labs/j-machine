import { normalizePath } from './filesystem.js';
import { parseCommand } from './commands.js';
import { breakpointSpec } from '../network/commands.js';

export const LISTENER_HELP = `FILES    ls [path] · cd path · pwd · edit path · new path · mkdir path
         save · cp from to · mv from to · trash path · restore [id] · cat path
MACHINE  compile [path] · run · continue · pause · restart
         step [source|instruction|cycle] · reset · nodes 2|4|16|512 · inspect node
NETWORK  packets [filter] · packet id · break-network inject|deliver|link|handler|stall
         Conditions: node=0 src=0 dst=1 port=2 priority=0 handler=0x1000 cycles=20
         delete-network-breakpoint id · trace-cycle n · trace-live
         save-trace [path] · open-trace path
KEYBOARD commands · command id · keymap-reload · M-x searches all actions
DESKTOP  window files|editor|machine|geometry|debugger|listener|packets|waiting|history|display|build|tutorial
         tile development|editing|debugging|building|network|graphics|documentation
MANUAL   help [topic] · doc [topic or search words] · tutorial · window documentation · clear
BUILD    use-build path · build [target] · load output.image

Pathnames are relative to the listener's current directory. Quote spaces.
Files and drafts live in this browser. Use Export for a separate copy.
Compile builds and loads the selected C buffer. Project builds produce image
files: select a graph and target, Build, Load, then Run (F5).`;

export async function runListenerCommand(ide, text) {
  if (!text.trim()) return;
  ide.message([`${ide.cwd}> `, { type: 'command', command: text, text }], 'command');
  await ide.perform(async () => {
    const [name, ...args] = parseCommand(text);
    const path = value => normalizePath(value ?? '.', ide.cwd);
    const requireArgs = count => {
      if (args.length !== count) throw new Error(`${name} expects ${count} argument${count === 1 ? '' : 's'}. Quote pathnames containing spaces.`);
    };
    ide.tryFlush();
    let result;
    switch (name.toLowerCase()) {
      case 'command': requireArgs(1); await ide.services.command(args[0]); break;
      case 'commands': result = ide.services.commandList?.().map(c => `${c.id}  ${c.label}`).join('\n'); break;
      case 'packets':
        if (!ide.network) throw new Error('Load a machine first.');
        ide.setNetworkFilter(args.join(' '));
        ide.services.openWindow?.('packets');
        break;
      case 'packet':
        requireArgs(1);
        if (!ide.network?.packets.has(Number(args[0]))) throw new Error('No such packet in this capture.');
        ide.selectNetworkPacket(Number(args[0]));
        ide.services.openWindow?.('packets');
        break;
      case 'break-network':
        if (!args.length) throw new Error('break-network inject|deliver|link|handler|stall [conditions]');
        ide.addNetworkBreakpoint(breakpointSpec(args[0], args.slice(1).join(' ')));
        break;
      case 'delete-network-breakpoint':
        requireArgs(1);
        ide.removeNetworkBreakpoint(Number(args[0]));
        break;
      case 'trace-cycle':
        requireArgs(1);
        if (!ide.network || !Number.isSafeInteger(Number(args[0])) || Number(args[0]) < 0 || Number(args[0]) > ide.network.cycle) {
          throw new Error('Cycle is outside this capture.');
        }
        ide.setNetworkCursor(Number(args[0]));
        ide.services.openWindow?.('history');
        break;
      case 'trace-live':
        ide.returnToLiveTrace();
        break;
      case 'save-trace':
        if (args.length) { requireArgs(1); ide.fs.create(path(args[0]), await ide.traceText()); }
        else await ide.services.saveTrace?.();
        break;
      case 'open-trace':
        requireArgs(1);
        ide.openTrace(ide.fs.read(path(args[0])));
        break;
      case 'keymap-reload': ide.services.reloadKeymap?.(); break;
      case 'tutorial': await ide.services.command('tutorial'); break;
      case 'help':
        if (args.length) ide.services.openDocumentation?.(args.join(' '));
        else result = [LISTENER_HELP, '\n\nRead: ', { type: 'documentation', topic: 'welcome', text: 'Manual' }, ' · ', { type: 'documentation', topic: 'build', text: 'Project builds' }, ' · ', { type: 'documentation', topic: 'keyboard', text: 'Keyboard' }];
        break;
      case 'doc': ide.services.openDocumentation?.(args.join(' ') || 'welcome'); break;
      case 'pwd': result = ide.cwd; break;
      case 'ls':
        result = ide.fs.list(path(args[0])).flatMap(e => [`${e.kind === 'directory' ? 'DIR ' : e.draft !== undefined ? 'MOD ' : '    '} `, { type: 'path', path: e.path, text: `${e.name}${e.kind === 'directory' ? '/' : ''}` }, '\n']);
        if (!result.length) result = '(empty directory)';
        break;
      case 'cd':
        requireArgs(1);
        if (ide.fs.stat(path(args[0])).kind !== 'directory') throw new Error('Not a directory.');
        ide.cwd = path(args[0]);
        ide.tryPersistSession();
        ide.emit('cwd');
        break;
      case 'open': case 'edit': requireArgs(1); ide.openFile(path(args[0])); break;
      case 'new': requireArgs(1); ide.newFile(path(args[0])); break;
      case 'mkdir': requireArgs(1); ide.fs.mkdir(path(args[0])); break;
      case 'save': requireArgs(0); ide.save(); break;
      case 'cp': case 'mv': requireArgs(2); ide.fs[name.toLowerCase() === 'cp' ? 'copy' : 'move'](path(args[0]), path(args[1])); break;
      case 'trash': requireArgs(1); ide.fs.remove(path(args[0])); result = 'Moved to trash. Use restore to recover the latest entry.'; break;
      case 'restore': {
        const item = args[0] ? ide.fs.data.trash.find(e => e.id === args[0] || e.path === path(args[0])) : ide.fs.data.trash[0];
        if (!item) throw new Error('No matching trash entry.');
        result = `Restored ${ide.fs.restore(item.id)}`;
        break;
      }
      case 'cat':
        requireArgs(1);
        result = ide.fs.read(path(args[0]));
        if (result.length > 16000) result = `${result.slice(0, 16000)}\n… Open the file to read the rest.`;
        break;
      case 'compile': await ide.compile(args[0] ? path(args[0]) : ide.activePath); break;
      case 'use-build': requireArgs(1); ide.selectBuildFile(path(args[0])); result = `Build file: ${ide.buildFile}`; break;
      case 'build':
        if (args.length > 1) throw new Error('build accepts one target. Use a phony target to group outputs.');
        await ide.build(args[0]);
        break;
      case 'load': requireArgs(1); await ide.loadArtifact(path(args[0])); break;
      case 'run': await ide.run(); break;
      case 'continue': await ide.execute(); break;
      case 'pause': ide.pause(); break;
      case 'step': {
        const mode = args[0] ?? 'instruction';
        if (!['source', 'instruction', 'cycle'].includes(mode)) throw new Error('step source | instruction | cycle');
        await ide.execute(mode === 'cycle' ? 'cycles' : mode);
        break;
      }
      case 'reset': ide.reset(); break;
      case 'restart': await ide.restart(); break;
      case 'nodes': requireArgs(1); ide.setNodes(Number(args[0])); break;
      case 'inspect': requireArgs(1); ide.selectNode(Number(args[0])); ide.services.openWindow?.('debugger'); break;
      case 'window': requireArgs(1); ide.services.openWindow?.(args[0]); break;
      case 'tile': requireArgs(1); ide.services.layout?.(args[0]); break;
      case 'clear': ide.logs = []; ide.emit('log'); break;
      default: throw new Error(`Unknown command: ${name}. Type help for available commands.`);
    }
    if (result !== undefined) ide.message(result);
  });
}
