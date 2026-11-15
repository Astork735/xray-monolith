#include "hand_bind_fixture.h"
#include "check.h"
#include <cstdio>
using namespace vr;
int main(int argc,char** argv)
{
    FILE* out=argc>1 ? std::fopen(argv[1],"w") : stdout;
    CHECK(out);
    std::fprintf(out,"{\"hands\":[");
    for (int side=0;side<2;++side)
    {
        HandRig bind,rig; V3 palm,forward,index;
        fixture::StockHand(side,bind,palm,forward,index);
        fixture::StockHand(side,rig,palm,forward,index,true);
        std::fprintf(out,"%s{\"side\":%d,\"palm\":[%g,%g,%g],\"index\":[%g,%g,%g],\"poses\":[",
            side ? "," : "",side,palm.x,palm.y,palm.z,index.x,index.y,index.z);
        for (int pose=0;pose<11;++pose)
        {
            std::fprintf(out,"%s{\"pose\":%d,\"digits\":[",pose ? "," : "",pose);
            for (int d=0;d<5;++d)
            {
                float curls[4]={}; float opposition=0.f;
                if ((pose>=1 && pose<=5 && d==pose-1) || (pose==9 && d<2) || pose==10 || (pose==8 && d==0))
                { curls[0]=d ? 0.8f : 0.4f; curls[1]=d ? 1.f : 0.6f; curls[2]=d ? 0.7f : 0.6f; }
                if (d==0 && (pose==6 || pose==8 || pose>=9)) opposition=0.6f;
                if (d==0 && pose==7) { curls[0]=0.4f; curls[1]=0.6f; curls[2]=0.6f; }
                Frame neutral[4],posed[4],positive[4]; const float zero[4]={};
                rig.Pose(d,Frame(),zero,0.f,neutral); rig.Pose(d,Frame(),curls,opposition,posed);
                std::fprintf(out,"%s{\"digit\":%d,\"joints\":[",d ? "," : "",d);
                for (int j=0;j<3;++j)
                {
                    const auto& joint=rig.digit[d].joint[j];
                    CHECK(std::abs(joint.length-bind.digit[d].joint[j].length)<1e-6f);
                    CHECK(std::abs(Length(rig.Tip(d,j,posed[j])-posed[j].c)-joint.length)<1e-6f);
                    const V3 direction=Normalized(rig.Tip(d,j,neutral[j])-neutral[j].c);
                    // The extended reference lies in the palm's plane to the
                    // precision its hinge-only extension is searched at.
                    if (d) CHECK(std::abs(Dot(direction,palm))<0.03f);
                    if (pose==0)
                    {
                        Frame original[4]; bind.Pose(d,Frame(),zero,0.f,original);
                        const V3 old=Normalized(bind.Tip(d,j,original[j])-original[j].c);
                        std::fprintf(stderr,"hand %d digit %d joint %d: bind palm angle %.2f deg -> neutral %.2f deg; length %.2f mm\n",side,d,j,
                            std::asin(std::max(-1.f,std::min(1.f,Dot(old,palm))))*57.29578f,
                            std::asin(std::max(-1.f,std::min(1.f,Dot(direction,palm))))*57.29578f,joint.length*1000.f);
                    }
                    float one[4]={}; one[j]=0.05f; rig.Pose(d,Frame(),one,0.f,positive);
                    // Fingers flex toward the palm; the thumb across it,
                    // toward the little finger (as its bind pose bends).
                    const V3 moved=rig.Tip(d,j,positive[j])-rig.Tip(d,j,neutral[j]);
                    if (d) CHECK(Dot(moved,palm)>0.f);
                    else CHECK(Dot(moved,index)<0.f);
                    const V3 p=posed[j].c,tip=rig.Tip(d,j,posed[j]);
                    const V3 axis=posed[j].Rotate(joint.hinge);
                    std::fprintf(out,"%s{\"joint\":%d,\"p\":[%g,%g,%g],\"tip\":[%g,%g,%g],\"axis\":[%g,%g,%g]}",
                        j ? "," : "",j,p.x,p.y,p.z,tip.x,tip.y,tip.z,axis.x,axis.y,axis.z);
                }
                if (!d)
                {
                    Frame opp[4]; rig.Pose(0,Frame(),zero,0.1f,opp);
                    // Opposition is palmar abduction: in front of the palm.
                    CHECK(Dot(rig.Tip(0,2,opp[2])-rig.Tip(0,2,neutral[2]),palm)>0.f);
                    CHECK(std::abs(Dot(rig.digit[0].opposition,rig.digit[0].joint[0].hinge))<1e-5f);
                }
                std::fprintf(out,"]}");
            }
            std::fprintf(out,"]}");
        }
        std::fprintf(out,"]}");
    }
    std::fprintf(out,"]}\n");
    if (out!=stdout) std::fclose(out);
    return 0;
}
