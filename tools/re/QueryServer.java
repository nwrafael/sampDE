// Ghidra post-script: serves analysis queries on 127.0.0.1:5151, one command per connection.
// Commands: dec <addr|name>, dis <addr> [n], xref <addr>, str <regex>, callers <addr>, callees <addr>,
//           bytes <addr> [n], rename <addr> <name>, save, quit
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Data;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.symbol.Reference;
import ghidra.program.model.symbol.SourceType;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.io.PrintWriter;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.util.regex.Pattern;

public class QueryServer extends GhidraScript {
	private DecompInterface decompiler;

	@Override
	protected void run() throws Exception {
		decompiler = new DecompInterface();
		decompiler.openProgram(currentProgram);
		try (ServerSocket server = new ServerSocket(5151, 0, InetAddress.getLoopbackAddress())) {
			println("QueryServer ready");
			while (true) {
				try (Socket s = server.accept();
					BufferedReader in = new BufferedReader(new InputStreamReader(s.getInputStream()));
					PrintWriter out = new PrintWriter(s.getOutputStream(), true)) {
					String line = in.readLine();
					if (line == null)
						continue;
					if (line.trim().equals("quit"))
						break;
					try {
						out.print(handle(line.trim()));
					}
					catch (Exception e) {
						out.println("error: " + e);
					}
				}
			}
		}
	}

	private Address addr(String s) {
		if (s.startsWith("0x"))
			return toAddr(s.substring(2));
		Function f = getGlobalFunctions(s).stream().findFirst().orElse(null);
		return f != null ? f.getEntryPoint() : toAddr(s);
	}

	private String fnName(Address a) {
		Function f = getFunctionContaining(a);
		return f == null ? "?" : f.getName() + "@" + f.getEntryPoint();
	}

	private String handle(String line) throws Exception {
		String[] p = line.split("\\s+", 3);
		String cmd = p[0];
		StringBuilder sb = new StringBuilder();
		switch (cmd) {
			case "dec": {
				Function f = getFunctionContaining(addr(p[1]));
				if (f == null)
					return "no function\n";
				DecompileResults r = decompiler.decompileFunction(f, 120, monitor);
				return r.decompileCompleted() ? r.getDecompiledFunction().getC() : "decompile failed: " + r.getErrorMessage() + "\n";
			}
			case "dis": {
				int n = p.length > 2 ? Integer.parseInt(p[2]) : 40;
				Instruction ins = getInstructionAt(addr(p[1]));
				if (ins == null)
					ins = getInstructionAfter(addr(p[1]));
				for (int i = 0; i < n && ins != null; i++, ins = ins.getNext())
					sb.append(ins.getAddress()).append("  ").append(ins).append('\n');
				return sb.toString();
			}
			case "xref": {
				for (Reference r : getReferencesTo(addr(p[1])))
					sb.append(r.getFromAddress()).append(' ').append(r.getReferenceType()).append(" in ").append(fnName(r.getFromAddress())).append('\n');
				return sb.toString();
			}
			case "str": {
				Pattern re = Pattern.compile(line.substring(4));
				int count = 0;
				for (Data d : currentProgram.getListing().getDefinedData(true)) {
					if (!d.hasStringValue())
						continue;
					String v = String.valueOf(d.getValue());
					if (!re.matcher(v).find())
						continue;
					sb.append(d.getAddress()).append(" \"").append(v).append("\"\n");
					for (Reference r : getReferencesTo(d.getAddress()))
						sb.append("    <- ").append(r.getFromAddress()).append(" in ").append(fnName(r.getFromAddress())).append('\n');
					if (++count >= 50)
						break;
				}
				return sb.toString();
			}
			case "callers": {
				Function f = getFunctionContaining(addr(p[1]));
				for (Function c : f.getCallingFunctions(monitor))
					sb.append(c.getName()).append('@').append(c.getEntryPoint()).append('\n');
				return sb.toString();
			}
			case "callees": {
				Function f = getFunctionContaining(addr(p[1]));
				for (Function c : f.getCalledFunctions(monitor))
					sb.append(c.getName()).append('@').append(c.getEntryPoint()).append('\n');
				return sb.toString();
			}
			case "bytes": {
				int n = p.length > 2 ? Integer.parseInt(p[2]) : 32;
				for (byte b : getBytes(addr(p[1]), n))
					sb.append(String.format("%02X ", b));
				return sb.append('\n').toString();
			}
			case "rename": {
				Function f = getFunctionAt(addr(p[1]));
				int tx = currentProgram.startTransaction("rename");
				try {
					if (f != null)
						f.setName(p[2], SourceType.USER_DEFINED);
					else
						createLabel(addr(p[1]), p[2], true, SourceType.USER_DEFINED);
				}
				finally {
					currentProgram.endTransaction(tx, true);
				}
				return "ok\n";
			}
			case "save": {
				currentProgram.save("QueryServer", monitor);
				return "saved\n";
			}
			default:
				return "unknown command\n";
		}
	}
}
