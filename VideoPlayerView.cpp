#include "framework.h"
#include "VideoPlayerApp.h"
#include "VideoPlayerDoc.h"
#include "VideoPlayerView.h"

#include "Interface.h"

#ifdef _DEBUG
#define new DEBUG_NEW
#endif

IMPLEMENT_DYNCREATE(CVideoPlayerView, CView)

BEGIN_MESSAGE_MAP(CVideoPlayerView, CView)
	ON_WM_CREATE()
	ON_WM_SIZE()
	ON_WM_KEYDOWN()
	ON_COMMAND(ID_BUTTON_PLAY, &CVideoPlayerView::OnButtonPlay)
	ON_COMMAND(ID_BUTTON_PAUSE, &CVideoPlayerView::OnButtonPause)
	ON_COMMAND(ID_BUTTON_STOP, &CVideoPlayerView::OnButtonStop)
	ON_COMMAND(ID_PLAYBACKSPEED_50X, &CVideoPlayerView::OnPlaybackspeed50x)
	ON_COMMAND(ID_PLAYBACKSPEED_20X, &CVideoPlayerView::OnPlaybackspeed20x)
	ON_COMMAND(ID_PLAYBACKSPEED_10X, &CVideoPlayerView::OnPlaybackspeed10x)
	ON_COMMAND(ID_PLAYBACKSPEED_5X, &CVideoPlayerView::OnPlaybackspeed5x)
	ON_COMMAND(ID_PLAYBACKSPEED_2X, &CVideoPlayerView::OnPlaybackspeed2x)
	ON_COMMAND(ID_PLAYBACKSPEED_NORMAL, &CVideoPlayerView::OnPlaybackspeedNormal)
	ON_COMMAND(ID_PLAYBACKSPEED_1, &CVideoPlayerView::OnPlaybackspeed1)
	ON_COMMAND(ID_PLAYBACKSPEED_2, &CVideoPlayerView::OnPlaybackspeed2)
	ON_COMMAND(ID_PLAYBACKSPEED_3, &CVideoPlayerView::OnPlaybackspeed3)
	ON_COMMAND(ID_PLAYBACKSPEED_4, &CVideoPlayerView::OnPlaybackspeed4)
	ON_COMMAND(ID_PLAYBACKSPEED_5, &CVideoPlayerView::OnPlaybackspeed5)
END_MESSAGE_MAP()

CVideoPlayerView::CVideoPlayerView() noexcept
{
}

CVideoPlayerView::~CVideoPlayerView()
{
	ReleasePlayerInstance(m_playerInstance);
}

BOOL CVideoPlayerView::PreCreateWindow(CREATESTRUCT& cs)
{
	return CView::PreCreateWindow(cs);
}

void CVideoPlayerView::OnDraw(CDC* /*pDC*/)
{
	CVideoPlayerDoc* pDoc = GetDocument();
	ASSERT_VALID(pDoc);
	if (!pDoc)
		return;
}

#ifdef _DEBUG
void CVideoPlayerView::AssertValid() const
{
	CView::AssertValid();
}

void CVideoPlayerView::Dump(CDumpContext& dc) const
{
	CView::Dump(dc);
}

CVideoPlayerDoc* CVideoPlayerView::GetDocument() const // non-debug version is inline
{
	ASSERT(m_pDocument->IsKindOf(RUNTIME_CLASS(CVideoPlayerDoc)));
	return (CVideoPlayerDoc*)m_pDocument;
}
#endif //_DEBUG

int CVideoPlayerView::OnCreate(LPCREATESTRUCT lpCreateStruct)
{
	if (CView::OnCreate(lpCreateStruct) == -1)
		return -1;

	HRESULT hr = CreatePlayerInstance(GetSafeHwnd(), NULL, &m_playerInstance);
	if (FAILED(hr))
	{
		AfxMessageBox(_T("Failed to create player instance."));
		return -1;
    }

	return 0;
}

void CVideoPlayerView::OnSize(UINT nType, int cx, int cy)
{
	CView::OnSize(nType, cx, cy);

	if (m_playerInstance == 0)
		return;

	RECT newWindowPos{};
	newWindowPos.left = 0;
	newWindowPos.top = 0;
	newWindowPos.right = cx;
	newWindowPos.bottom = cy;

	HRESULT hr = SetPlayerWindowPos(m_playerInstance, newWindowPos);
	if (FAILED(hr))
	{
		AfxMessageBox(_T("Failed to set player window position."));
    }
}

void CVideoPlayerView::OnKeyDown(UINT nChar, UINT nRepCnt, UINT nFlags)
{
	if (nChar == VK_SPACE)
	{
		if (m_playbackState == PlaybackState::Playing)
		{
			OnButtonPause();
		}
		else
		{
			OnButtonPlay();
		}
	}

	CView::OnKeyDown(nChar, nRepCnt, nFlags);
}

void CVideoPlayerView::OnButtonPlay()
{
	if (m_playbackState == PlaybackState::Paused)
	{
		HRESULT hr = PlayResume(m_playerInstance);
		if (FAILED(hr))
		{
			AfxMessageBox(_T("Failed to resume."));
		}
		else
		{
			m_playbackState = PlaybackState::Playing;
		}
	}
	else
	{
		HRESULT hr = PlayLive(m_playerInstance, 1, 1);
		if (FAILED(hr))
		{
			AfxMessageBox(_T("Failed to play."));
		}
		else
		{
			m_playbackState = PlaybackState::Playing;
		}
	}
}

void CVideoPlayerView::OnButtonPause()
{
	if (m_playbackState == PlaybackState::Playing)
	{
		HRESULT hr = PlayPause(m_playerInstance);
		if (FAILED(hr))
		{
			AfxMessageBox(_T("Failed to pause."));
		}
		else
		{
			m_playbackState = PlaybackState::Paused;
		}
	}
}

void CVideoPlayerView::OnButtonStop()
{
	HRESULT hr = PlayStop(m_playerInstance);
	if (FAILED(hr))
	{
		AfxMessageBox(_T("Failed to stop."));
	}
	else
	{
		m_playbackState = PlaybackState::Stopped;
	}
}

void CVideoPlayerView::OnPlaybackspeed50x()
{
	HRESULT hr = SetPlaybackSpeed(m_playerInstance, 5);
	if (FAILED(hr))
	{
		AfxMessageBox(_T("Failed to set palyback speed."));
	}
}

void CVideoPlayerView::OnPlaybackspeed20x()
{
	HRESULT hr = SetPlaybackSpeed(m_playerInstance, 4);
	if (FAILED(hr))
	{
		AfxMessageBox(_T("Failed to set palyback speed."));
	}
}

void CVideoPlayerView::OnPlaybackspeed10x()
{
	HRESULT hr = SetPlaybackSpeed(m_playerInstance, 3);
	if (FAILED(hr))
	{
		AfxMessageBox(_T("Failed to set palyback speed."));
	}
}

void CVideoPlayerView::OnPlaybackspeed5x()
{
	HRESULT hr = SetPlaybackSpeed(m_playerInstance, 2);
	if (FAILED(hr))
	{
		AfxMessageBox(_T("Failed to set palyback speed."));
	}
}

void CVideoPlayerView::OnPlaybackspeed2x()
{
	HRESULT hr = SetPlaybackSpeed(m_playerInstance, 1);
	if (FAILED(hr))
	{
		AfxMessageBox(_T("Failed to set palyback speed."));
	}
}

void CVideoPlayerView::OnPlaybackspeedNormal()
{
	HRESULT hr = SetPlaybackSpeed(m_playerInstance, 0);
	if (FAILED(hr))
	{
		AfxMessageBox(_T("Failed to set palyback speed."));
	}
}

void CVideoPlayerView::OnPlaybackspeed1()
{
	HRESULT hr = SetPlaybackSpeed(m_playerInstance, -1);
	if (FAILED(hr))
	{
		AfxMessageBox(_T("Failed to set palyback speed."));
	}
}

void CVideoPlayerView::OnPlaybackspeed2()
{
	HRESULT hr = SetPlaybackSpeed(m_playerInstance, -2);
	if (FAILED(hr))
	{
		AfxMessageBox(_T("Failed to set palyback speed."));
	}
}

void CVideoPlayerView::OnPlaybackspeed3()
{
	HRESULT hr = SetPlaybackSpeed(m_playerInstance, -3);
	if (FAILED(hr))
	{
		AfxMessageBox(_T("Failed to set palyback speed."));
	}
}

void CVideoPlayerView::OnPlaybackspeed4()
{
	HRESULT hr = SetPlaybackSpeed(m_playerInstance, -4);
	if (FAILED(hr))
	{
		AfxMessageBox(_T("Failed to set palyback speed."));
	}
}

void CVideoPlayerView::OnPlaybackspeed5()
{
	HRESULT hr = SetPlaybackSpeed(m_playerInstance, -5);
	if (FAILED(hr))
	{
		AfxMessageBox(_T("Failed to set palyback speed."));
	}
}
