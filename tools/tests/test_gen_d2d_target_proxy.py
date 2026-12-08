"""gen_d2d_target_proxy: the forwarding members from a d2d1.h - here a few of its methods, written
as the SDK writes them (SAL annotations, CONST, a default of NULL)."""

import subprocess  # nosec B404  # runs the generator itself with this Python, no shell
import sys
from pathlib import Path

TOOL = Path(__file__).resolve().parent.parent / "gen_d2d_target_proxy.py"
HEADER = """
    MIDL_INTERFACE("2cd90691-12e2-11dc-9fed-001143a055f9") ID2D1Resource  : public IUnknown
    {
    public:
        STDMETHOD_(void, GetFactory)(
            _Outptr_ ID2D1Factory **factory
            ) CONST PURE;
    }; // interface ID2D1Resource

    MIDL_INTERFACE("2cd90694") ID2D1RenderTarget  : public ID2D1Resource
    {
        STDMETHOD(CreateBitmap)(
            D2D1_SIZE_U size,
            _In_opt_ CONST void *srcData,
            UINT32 pitch,
            _COM_Outptr_ ID2D1Bitmap **bitmap
            ) PURE;
        STDMETHOD_(void, SetTags)(
            D2D1_TAG tag1,
            D2D1_TAG tag2
            ) PURE;
        STDMETHOD_(BOOL, IsSupported)(
            _In_reads_(count) CONST D2D1_RENDER_TARGET_PROPERTIES *renderTargetProperties,
            UINT32 flags = NULL
            ) CONST PURE;
        STDMETHOD(Flush)(
            ) PURE;
    }; // interface ID2D1RenderTarget
"""


def test_generates_the_forwarding_members(tmp_path: Path) -> None:
    header = tmp_path / "d2d1.h"
    header.write_text(HEADER, encoding="utf-8")
    generated = tmp_path / "out.inc"
    done = subprocess.run(  # nosec B603  # this Python on the generator, no shell
        [sys.executable, "-I", str(TOOL), str(header), str(generated)],
        capture_output=True,
        text=True,
        timeout=60,
        check=False,
    )
    assert done.returncode == 0, done.stderr
    assert done.stdout == "5 methods: GetFactory CreateBitmap SetTags IsSupported Flush\n"
    assert generated.read_text(encoding="utf-8").splitlines() == [
        "// Generated from the SDK's d2d1.h (ID2D1Resource, ID2D1RenderTarget): each pure virtual",
        "// forwarded to the real target. Regenerate rather than edit.",
        "  void STDMETHODCALLTYPE GetFactory(_Outptr_ ID2D1Factory **factory) const noexcept"
        " override { real_->GetFactory(factory); }",
        "  HRESULT STDMETHODCALLTYPE CreateBitmap(D2D1_SIZE_U size, _In_opt_ CONST void *srcData,"
        " UINT32 pitch, _COM_Outptr_ ID2D1Bitmap **bitmap) noexcept override"
        " { return real_->CreateBitmap(size, srcData, pitch, bitmap); }",
        "  void STDMETHODCALLTYPE SetTags(D2D1_TAG tag1, D2D1_TAG tag2) noexcept override"
        " { real_->SetTags(tag1, tag2); }",
        "  BOOL STDMETHODCALLTYPE IsSupported(_In_reads_(count) CONST D2D1_RENDER_TARGET_PROPERTIES"
        " *renderTargetProperties, UINT32 flags = nullptr) const noexcept override"
        " { return real_->IsSupported(renderTargetProperties, flags); }",
        "  HRESULT STDMETHODCALLTYPE Flush() noexcept override { return real_->Flush(); }",
    ]
