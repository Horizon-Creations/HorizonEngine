#include "HorizonRendering/RenderPass.h"
#include <algorithm>
#include <cstdint>
#include "HorizonRendering/RenderObject.h"
#include "HorizonRendering/RenderConstants.h"
#include "HorizonRendering/FrustumCuller.h"

namespace
{
	// The next `n` instances of a run into dst, from object sortedIndices[k], instance inObj on;
	// k and inObj move past them, so a run cut into several draws continues where the last one
	// stopped. Laid out serially, filled on the workers (RenderWorld::writeInstancePieces).
	void fillRunInstances(const RenderWorld& world, const std::vector<uint32_t>& sortedIndices,
	                      size_t& k, uint32_t& inObj, size_t n, glm::mat4* dst)
	{
		std::vector<RenderWorld::InstancePiece> pieces;
		size_t pos = 0;
		while (pos < n)
		{
			const RenderObject& o   = world.objects[sortedIndices[k]];
			const uint32_t      cnt = world.instanceCountOf(o);
			const uint32_t take = static_cast<uint32_t>(std::min<size_t>(cnt - inObj, n - pos));
			if (o.isCluster()) world.addInstancePiece(pieces, o, inObj, take, pos);
			else               dst[pos] = o.transform;   // one matrix: copied here, no piece
			pos   += take;
			inObj += take;
			if (inObj == cnt) { ++k; inObj = 0; }
		}
		world.writeInstancePieces(pieces, dst);
	}
}

// ─── GeometryPass ───────────────────────────────────────────────────────────
// Turns the culled + sorted visible objects into draw calls. It produces no
// GPU work itself — the backend replays the resulting command buffer with its
// own pipeline + per-frame state (camera, lights). It is the one pass every
// backend wires into its graph; which of the others join it is the backend's
// choice (GL: Shadow → Geometry → PostProcess; D3D11/D3D12: Shadow → Geometry;
// Metal/Vulkan: Geometry alone, their shadow and tonemap work is encoded
// outside the graph).
void GeometryPass::execute(const RenderWorld&           world,
                           const std::vector<uint32_t>& sortedIndices,
                           CommandBuffer&               outCmds)
{
	// Batch consecutive runs of objects that share mesh + material.
	// The sorter already groups by mesh id, so runs are the common case.
	size_t i = 0;
	while (i < sortedIndices.size())
	{
		const uint32_t idx = sortedIndices[i];
		if (idx >= world.objects.size()) { ++i; continue; }

		const RenderObject& first = world.objects[idx];

		// Extend the run while the next valid index has the same key.
		size_t j = i + 1;
		while (j < sortedIndices.size())
		{
			const uint32_t jdx = sortedIndices[j];
			if (jdx >= world.objects.size()) break;
			const RenderObject& next = world.objects[jdx];
			if (next.meshAssetId != first.meshAssetId ||
			    next.materialAssetId != first.materialAssetId) break;
			// Per-entity param overrides make objects visually distinct even when
			// they share mesh+material — they must not be instanced together.
			if (!next.paramOverride.empty() || !first.paramOverride.empty()) break;
			// Same for a per-instance tint (particle color/alpha-over-life): two
			// particles at different points in their life share mesh+material but
			// must NOT be instanced together, or they'd all draw with one shared
			// tint. Identity tint (the default for everything else) always matches
			// identity, so non-particle batching is unaffected.
			if (next.instanceTint != first.instanceTint) break;
			// The shadow opt-out is one per-draw uniform lane, so a batch may only
			// hold objects that answer it the same way.
			if (next.receivesShadow != first.receivesShadow) break;
			// Landscape chunks of DIFFERENT terrains share mesh+material but each
			// samples its own painted weightmap, so they can't share a draw.
			if (next.weightmapTextureId != first.weightmapTextureId) break;
			// A multi-section mesh is drawn as one draw PER section (below), all
			// of them sharing the batch's instance list — so the run must agree
			// on the section table. Same mesh + same override normally means the
			// same table; comparing is what makes that a guarantee rather than an
			// assumption, and both lists are empty for every one-section mesh.
			if (next.sections != first.sections) break;
			++j;
		}

		DrawCall dc;
		dc.meshAssetId     = first.meshAssetId;
		dc.materialAssetId = first.materialAssetId;
		dc.mesh            = first.meshHandle;
		dc.material        = first.materialHandle;
		dc.transform       = first.transform;
		dc.entityId        = first.entityId;
		dc.lod             = first.lod;
		dc.contributesAO   = first.contributesAO;
		dc.backdrop        = first.backdrop;
		dc.receivesShadow  = first.receivesShadow; // batching guarantees the whole run shares this
		dc.baseColor       = first.baseColor;
		dc.metallic        = first.metallic;
		dc.roughness       = first.roughness;
		dc.opacity         = first.opacity;
		dc.instanceTint    = first.instanceTint; // batching guarantees the whole run shares this
		dc.paramOverride   = first.paramOverride; // per-entity HeParams block (empty = none)
		dc.weightmapTextureId = first.weightmapTextureId; // landscape layer weights

		// One draw (per section) over the instance list `d` already carries. It takes the
		// draw: the one-section case hands its instance list on instead of copying it.
		auto recordRun = [&](DrawCall&& d)
		{
			if (first.sections.empty())
			{
				// One-section mesh (and every primitive, terrain chunk, override):
				// exactly the draw this pass always recorded — whole index buffer,
				// one material, one DrawCall per run.
				outCmds.recordDraw(std::move(d));
				return;
			}
			// Multi-section mesh: one DrawCall per material slot over the same
			// instance list. The slot's own material rides in materialAssetId, so
			// the backends resolve it through the very same path as an entity
			// override — nothing downstream learns a new way to pick a material.
			for (size_t s = 0; s < first.sections.size(); ++s)
			{
				const RenderSection& sec = first.sections[s];
				// An empty slot has nothing to draw — and indexCount 0 would read
				// as "whole mesh" downstream, which is the one thing it must not.
				if (sec.indexCount == 0) continue;
				DrawCall sd        = d;
				sd.indexOffset     = sec.indexOffset;
				sd.indexCount      = sec.indexCount;
				sd.sectionIndex    = static_cast<int32_t>(s);
				sd.materialAssetId = sec.materialAssetId;
				// The slot's own material's scalars, not the whole mesh's: a
				// per-slot override can differ in colour AND opacity class.
				sd.baseColor       = sec.baseColor;
				sd.metallic        = sec.metallic;
				sd.roughness       = sec.roughness;
				sd.opacity         = sec.opacity;
				// The param block belongs to the entity's whole-mesh material
				// (RenderExtractor merges it for that one); a slot overridden with
				// another material draws that one plain.
				if (sec.materialAssetId != d.materialAssetId) sd.paramOverride.clear();
				outCmds.recordDraw(sd);
			}
		};

		// The instances the run stands for: one per ordinary object, a cluster's whole
		// block per cluster (foliage — RenderObject::instanceBlock). This is where a
		// cluster is unfolded; everything before it culled and sorted ONE object per bucket.
		size_t total = 0;
		for (size_t k = i; k < j; ++k)
			total += world.instanceCountOf(world.objects[sortedIndices[k]]);

		if (total <= 1)
		{
			// A single instance stays a plain draw: instanceTransforms empty, the
			// transform in dc.transform. Backends keep their non-instanced program for it.
			recordRun(std::move(dc));
		}
		else if (m_instanceSpans)
		{
			// The same draws, the instances read in place (DrawCall::instanceSpans): a span
			// per object, cut where a draw reaches kMaxInstancesPerDraw.
			size_t   k     = i;
			uint32_t inObj = 0;
			for (size_t from = 0; from < total; from += HE::kMaxInstancesPerDraw)
			{
				const size_t n = std::min<size_t>(total - from, HE::kMaxInstancesPerDraw);
				DrawCall chunk = dc;
				size_t   got   = 0;
				while (got < n)
				{
					const RenderObject& o   = world.objects[sortedIndices[k]];
					const uint32_t      cnt = world.instanceCountOf(o);
					const uint32_t take = static_cast<uint32_t>(std::min<size_t>(cnt - inObj, n - got));
					chunk.instanceSpans.push_back(world.instanceSpan(o, inObj, take));
					got   += take;
					inObj += take;
					if (inObj == cnt) { ++k; inObj = 0; }
				}
				// dc.transform as the copying path leaves it: untouched for one draw, the
				// draw's first instance for a cut run.
				if (total > HE::kMaxInstancesPerDraw) chunk.transform = chunk.instanceSpans.front().src[0];
				if (n == 1)
				{
					chunk.instanceCount = 1;   // "exactly one instance = empty list", as below
					chunk.instanceSpans.clear();
				}
				else
					chunk.instanceCount = static_cast<uint32_t>(n);
				recordRun(std::move(chunk));
			}
		}
		else if (total <= HE::kMaxInstancesPerDraw)
		{
			dc.instanceCount = static_cast<uint32_t>(total);
			dc.instanceTransforms.resize(total);
			size_t   k = i;
			uint32_t inObj = 0;
			fillRunInstances(world, sortedIndices, k, inObj, total, dc.instanceTransforms.data());
			recordRun(std::move(dc));
		}
		else
		{
			// More than one instanced draw may carry: cut the run into draws of at most
			// kMaxInstancesPerDraw. Without this every backend quietly fell back to one
			// draw per instance above its ring size (140k plants = 140k draws).
			// Each draw's list is filled straight from the objects, a cluster cut where a
			// draw is full; the whole run is no longer unfolded first and then copied.
			size_t   k      = i;   // the object the next instance comes from
			uint32_t inObj  = 0;   // and how many of its instances earlier draws took
			for (size_t from = 0; from < total; from += HE::kMaxInstancesPerDraw)
			{
				const size_t n = std::min<size_t>(total - from, HE::kMaxInstancesPerDraw);
				std::vector<glm::mat4> list(n);
				fillRunInstances(world, sortedIndices, k, inObj, n, list.data());
				DrawCall chunk   = dc;
				chunk.transform  = list[0];
				if (n == 1)
				{
					// The tail of a split can be one instance: keep the "exactly one
					// instance = empty list" contract.
					chunk.instanceCount = 1;
				}
				else
				{
					chunk.instanceCount      = static_cast<uint32_t>(n);
					chunk.instanceTransforms = std::move(list);
				}
				recordRun(std::move(chunk));
			}
		}
		i = j;
	}

	// Skinned objects are not in the culled+sorted set: they are always drawn in
	// submission order. Frustum-culling and sorting can be added in 4d.3+.
	for (const SkinnedRenderObject& obj : world.skinnedObjects)
	{
		SkinnedDrawCall dc;
		dc.meshAssetId     = obj.meshAssetId;
		dc.materialAssetId = obj.materialAssetId;
		dc.mesh          = obj.meshHandle;
		dc.material      = obj.materialHandle;
		dc.transform     = obj.transform;
		dc.instanceCount = 1;
		dc.entityId      = obj.entityId;
		dc.lod           = obj.lod;
		dc.receivesShadow  = obj.receivesShadow;
		// Colour + PBR of the entity's material. Opacity stays 1: no backend
		// sorts or blends a skinned mesh (GL uploads a flat 1.0 for it), so a
		// material alpha here would only leak into the target's alpha channel.
		dc.baseColor     = obj.baseColor;
		dc.metallic      = obj.metallic;
		dc.roughness     = obj.roughness;
		dc.boneMatrices  = obj.boneMatrices;
		dc.paramOverride = obj.paramOverride; // per-entity HeParams block (empty = none)
		if (obj.sections.empty())
		{
			outCmds.recordSkinnedDraw(dc);
			continue;
		}
		// Multi-section skinned mesh: the same one-draw-per-slot expansion as
		// the static path above, bones and all — every backend's skinned loop
		// applies DrawCall::indexOffset/indexCount through its DrawIndexRange
		// (D3D12/Vulkan spend one bone-ring slot per SECTION then).
		for (size_t s = 0; s < obj.sections.size(); ++s)
		{
			const RenderSection& sec = obj.sections[s];
			if (sec.indexCount == 0) continue;
			SkinnedDrawCall sd = dc;
			sd.indexOffset     = sec.indexOffset;
			sd.indexCount      = sec.indexCount;
			sd.sectionIndex    = static_cast<int32_t>(s);
			sd.materialAssetId = sec.materialAssetId;
			sd.baseColor       = sec.baseColor;   // opacity stays 1, see above
			sd.metallic        = sec.metallic;
			sd.roughness       = sec.roughness;
			if (sec.materialAssetId != dc.materialAssetId) sd.paramOverride.clear();
			outCmds.recordSkinnedDraw(sd);
		}
	}
}

// ─── ShadowPass ─────────────────────────────────────────────────────────────
// Records the shadow casters and the backend replays them depth-only from the
// light's POV (world.shadow.viewProj) into the shadow map. Skips everything when
// no directional light is present.
//
// Casters are culled against the LIGHT frustum, not the camera-culled
// sortedIndices the geometry pass uses: an object outside the camera view still
// casts a shadow into the visible scene as long as it lies within the shadow
// map's coverage. (Reusing the camera-culled set made shadows pop out the
// moment their caster left the screen, even though the caster still influenced
// the scene.)
void ShadowPass::execute(const RenderWorld&           world,
                         const std::vector<uint32_t>& /*sortedIndices*/,
                         CommandBuffer&               outCmds)
{
	if (!world.shadow.enabled || !m_recordDraws) return;
	const Frustum lightFrustum = Frustum::fromViewProj(world.shadow.viewProj);
	for (size_t idx = 0; idx < world.objects.size(); ++idx)
	{
		const RenderObject& obj = world.objects[idx];
		if (!obj.castsShadow) continue; // billboards (precip/particles) don't cast shadows
		if (obj.worldBounds.isValid() && !lightFrustum.intersects(obj.worldBounds))
			continue; // caster lies entirely outside the shadow map's coverage
		DrawCall dc;
		dc.meshAssetId   = obj.meshAssetId;
		dc.transform     = obj.transform;
		dc.instanceCount = 1;
		dc.entityId      = obj.entityId;
		dc.lod           = obj.lod;
		outCmds.recordDraw(dc);
	}
}

// ─── PostProcessPass ─────────────────────────────────────────────────────────
// Signals the backend that post-processing should run this frame. The actual
// fullscreen tonemap/bloom/FXAA passes are dispatched by the backend directly
// (they need per-backend pipeline state); this marker lets the graph and tests
// verify the pass executed without pulling in GPU code.
void PostProcessPass::execute(const RenderWorld&, const std::vector<uint32_t>&, CommandBuffer& outCmds)
{
	outCmds.recordPostProcess();
}

RenderPassIO ShadowPass::describe() const
{
    RenderPassIO io;
    io.output.id        = kShadowMapTarget;
    io.output.format    = RenderTargetFormat::Depth;
    io.output.sizeMode  = RenderTargetSize::Fixed;
    io.output.width     = 2048;
    io.output.height    = 2048;
    io.output.depth     = true;
    io.output.debugName = "shadowmap";
    return io;
}

RenderPassIO PostProcessPass::describe() const
{
    RenderPassIO io;
    io.output.id        = kBackbufferTarget; // tonemap to the backbuffer
    io.output.debugName = "backbuffer";
    io.inputs[0]        = kSceneColorTarget;
    io.inputCount       = 1;
    return io;
}
