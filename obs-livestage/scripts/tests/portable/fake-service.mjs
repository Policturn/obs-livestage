// Retain the portable tests' original /start and /close service contract.
import { startUpstream } from "../../mock/upstream.mjs";

export async function startFixture() {
	const { port, stats, send, drop, close } = await startUpstream();
	return { port, stats, send, drop, close };
}
