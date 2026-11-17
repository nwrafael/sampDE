// Ghidra pre-script: disables analyzers too slow for the 89MB game binary.
// x64 .pdata (exception handling) already provides function boundaries.
import ghidra.app.script.GhidraScript;

public class FastAnalysis extends GhidraScript {
	@Override
	protected void run() throws Exception {
		String[] off = {
			"Aggressive Instruction Finder",
			"Call Convention ID",
			"Decompiler Parameter ID",
			"Decompiler Switch Analysis",
			"Embedded Media",
			"Function ID",
			"Non-Returning Functions - Discovered",
			"PDB Universal",
			"Scalar Operand References",
			"Stack",
			"Variadic Function Signature Override",
			"x86 Constant Reference Analyzer",
		};
		for (String name : off) {
			setAnalysisOption(currentProgram, name, "false");
		}
	}
}
