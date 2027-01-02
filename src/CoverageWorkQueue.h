// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>

namespace CoverageWorkQueue
{
	template <uint32_t N>
	class Grid
	{
		static_assert(N > 1 && (N & (N-1)) == 0);
		static constexpr uint32_t total = N*N;
		std::array<uint32_t,total> entries{};
		std::array<bool,total> queued{};
		uint32_t head{}, tail{}, count{}, first{};
		int32_t centreX{}, centreY{};
		bool valid{};
	public:
		static uint32_t Index(int32_t x,int32_t y) { return (static_cast<uint32_t>(y)&(N-1))*N+(static_cast<uint32_t>(x)&(N-1)); }
		uint32_t Count() const { return count; }
		// The first look at every slot after a reset may go faster. Slots put back to be tried
		// again come up behind it and do not make it any longer.
		uint32_t Limit(uint32_t budget,uint32_t rush) const { return std::min(count,first ? budget*rush : budget); }
		bool Rushing() const { return first!=0; }
		void Reset() { queued.fill(false); head=tail=count=first=0; valid=false; }
		void Push(uint32_t index) {
			if (queued[index]) { return; }
			queued[index]=true; entries[tail]=index; tail=(tail+1)%total; ++count;
		}
		uint32_t Pop() {
			const auto index=entries[head];head=(head+1)%total;--count;first-=first!=0;queued[index]=false;return index;
		}
		// True when ground has entered the window. Where nothing of the old one is left, neither is what was queued.
		template<class Entering>
		bool Move(int32_t x,int32_t y,Entering&& entering) {
			if (valid && x==centreX && y==centreY) { return false; }
			const int64_t dx=static_cast<int64_t>(x)-centreX,dy=static_cast<int64_t>(y)-centreY;
			const int32_t bx=x-static_cast<int32_t>(N/2),by=y-static_cast<int32_t>(N/2);
			const auto add=[&](int32_t cx,int32_t cy) { const auto i=Index(cx,cy); entering(i);Push(i); };
			const bool all=!valid || std::abs(dx)>=N || std::abs(dy)>=N;
			if (all) {
				queued.fill(false); head=tail=count=0; first=total;
				// Ring by ring from the middle, so that the ground round the player comes first.
				const int32_t half=static_cast<int32_t>(N/2);
				for(int32_t ring=0;ring<=half;++ring) { for(int32_t oy=-ring;oy<=ring && oy<half;++oy) {
					const int32_t step=std::abs(oy)==ring ? 1 : 2*ring;
					for(int32_t ox=-ring;ox<=ring && ox<half;ox+=step) { add(x+ox,y+oy); }
				} }
			} else {
				const int32_t oldX=centreX-static_cast<int32_t>(N/2),oldY=centreY-static_cast<int32_t>(N/2);
				const int32_t startX=dx>0 ? oldX+N : bx,endX=dx>0 ? bx+N : oldX;
				for(int32_t cx=startX;cx<endX;++cx) { for(uint32_t cy=0;cy<N;++cy) { add(cx,by+cy); } }
				const int32_t startY=dy>0 ? oldY+N : by,endY=dy>0 ? by+N : oldY;
				for(int32_t cy=startY;cy<endY;++cy) { for(uint32_t cx=0;cx<N;++cx) { add(bx+cx,cy); } }
			}
			centreX=x;centreY=y;valid=true;
			return true;
		}
	};
}
